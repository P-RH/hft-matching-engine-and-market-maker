#include "OrderFlowSimulation.hpp"
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <numbers>
#include <numeric>
#include <queue>
#include <stdexcept>
#include <utility>

namespace lob {

double SimRng::normal() {
    const double u1 = 1.0 - uniform(); // (0, 1]
    const double u2 = uniform();
    return std::sqrt(-2.0 * std::log(u1)) * std::cos(2.0 * std::numbers::pi * u2);
}

std::vector<double> OrderFlowConfig::cstLimitRates(size_t levels) {
    std::vector<double> r(levels);
    for (size_t i = 0; i < levels; ++i) r[i] = 1.92 / std::pow(static_cast<double>(i + 1), 0.52);
    return r;
}

std::vector<double> OrderFlowConfig::cstCancelRates(size_t levels) {
    static constexpr double est[5] = {0.71, 0.81, 0.68, 0.56, 0.47};
    std::vector<double> r(levels);
    for (size_t i = 0; i < levels; ++i) r[i] = est[std::min<size_t>(i, 4)];
    return r;
}

OrderFlowConfig::OrderFlowConfig()
    : limitRate(cstLimitRates()), cancelRate(cstCancelRates()) {}

OrderFlowSimulator::OrderFlowSimulator(OrderFlowConfig cfg) : cfg_(std::move(cfg)) {
    if (cfg_.limitRate.empty() || cfg_.limitRate.size() != cfg_.cancelRate.size()) {
        throw std::invalid_argument("limitRate and cancelRate must be non-empty and the same length");
    }
    for (double c : cfg_.cancelRate) {
        if (c <= 0.0) throw std::invalid_argument("cancel rates must be positive");
    }
    if (cfg_.sampleInterval <= 0.0 || cfg_.requoteInterval <= 0.0 || cfg_.sessionLength <= 0.0) {
        throw std::invalid_argument("intervals and session length must be positive");
    }
}

namespace {

uint64_t splitmix64(uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

constexpr double kInf = std::numeric_limits<double>::infinity();

struct OwnOrder {
    OrderId id;
    Side side;
    Price price;
    Quantity remaining;
};

// State of one simulated path. Event loop:
//   - background arrivals: superposition of constant-rate Poisson streams
//     (limit buy/sell, market buy/sell, informed), drawn from `bg_`;
//   - scheduled cancellations: every noise limit order gets an exponential
//     lifetime at submission (constant per-order hazard);
//   - the sampling grid: fair value update (from `fv_`) and observation;
//   - the market maker's requote grid.
// Each background event consumes a fixed number of random draws whatever the
// book looks like, so the exogenous streams stay aligned across strategies.
class PathRunner {
public:
    PathRunner(const OrderFlowConfig& cfg, IMarketMaker* mm, uint64_t seed)
        : cfg_(cfg), mm_(mm),
          bg_(splitmix64(seed ^ 0xB4C0FFEEull)),
          fv_(splitmix64(seed ^ 0xFA1EULL)) {
        limitTotal_ = std::accumulate(cfg_.limitRate.begin(), cfg_.limitRate.end(), 0.0);
        totalRate_ = 2.0 * limitTotal_ + 2.0 * cfg_.marketOrderRate + cfg_.informedRate;
        owner_.push_back(Agent::Noise); // id 0 is never used
    }

    PathResult run() {
        const double tEnd = cfg_.endTime();
        const double dt = cfg_.sampleInterval;
        fair_ = static_cast<double>(cfg_.initialPriceTicks) + 0.5;
        seedBook();
        lastMid_ = fair_;
        if (mm_) mm_->reset();

        double nextArrival = bg_.exponential(totalRate_);
        size_t sampleIdx = 1;
        double nextSample = dt;
        size_t quoteIdx = 0;
        double nextQuote = mm_ ? cfg_.burnIn : kInf;

        while (true) {
            const double nextCancel = cancels_.empty() ? kInf : cancels_.top().first;
            const double tn = std::min({nextArrival, nextCancel, nextSample, nextQuote});
            if (tn >= tEnd) break;
            t_ = tn;
            if (tn == nextSample) {
                fair_ += cfg_.fairValueVolTicks * std::sqrt(dt) * fv_.normal();
                if (measuring()) record();
                ++sampleIdx;
                nextSample = static_cast<double>(sampleIdx) * dt;
            } else if (tn == nextQuote) {
                requote();
                ++quoteIdx;
                nextQuote = cfg_.burnIn + static_cast<double>(quoteIdx) * cfg_.requoteInterval;
            } else if (tn == nextCancel) {
                const OrderId id = cancels_.top().second;
                cancels_.pop();
                if (book_.hasOrder(id)) book_.cancelOrder(id, 0);
            } else {
                arrival();
                nextArrival = t_ + bg_.exponential(totalRate_);
            }
            ++out_.events;
        }

        t_ = tEnd;
        record();
        if (mm_) finishMarketMaker();
        return std::move(out_);
    }

private:
    [[nodiscard]] bool measuring() const noexcept { return t_ >= cfg_.burnIn - 1e-9; }

    OrderId newId(Agent a) {
        owner_.push_back(a);
        return nextId_++;
    }

    double mid() {
        const auto bb = book_.getBestBid();
        const auto ba = book_.getBestAsk();
        if (bb && ba) lastMid_ = 0.5 * static_cast<double>(*bb + *ba);
        return lastMid_;
    }

    // Start near the CST steady state: lambda(i) / theta(i) unit orders at
    // distance i from the opposite best, spread of one tick.
    void seedBook() {
        const Price p0 = cfg_.initialPriceTicks;
        for (size_t i = 1; i <= cfg_.limitRate.size(); ++i) {
            const int n = static_cast<int>(std::lround(cfg_.limitRate[i - 1] / cfg_.cancelRate[i - 1]));
            for (int j = 0; j < n; ++j) {
                placeNoiseLimit(Side::BUY, p0 + 1 - static_cast<Price>(i), i, bg_.uniform());
                placeNoiseLimit(Side::SELL, p0 + static_cast<Price>(i), i, bg_.uniform());
            }
        }
    }

    void placeNoiseLimit(Side side, Price price, size_t level, double uLife) {
        if (!book_.priceBand().contains(price)) return;
        const OrderId id = newId(Agent::Noise);
        const auto r = book_.addLimitOrder(id, side, price, cfg_.noiseOrderSize, 0);
        if (!r.trades.empty()) throw std::logic_error("noise limit order crossed the book");
        const double life = -std::log1p(-uLife) / cfg_.cancelRate[level - 1];
        cancels_.emplace(t_ + life, id);
    }

    void arrival() {
        // Always three draws, so the stream does not depend on book state.
        const double uType = bg_.uniform() * totalRate_;
        const double uLevel = bg_.uniform() * limitTotal_;
        const double uLife = bg_.uniform();

        size_t level = 1;
        double acc = cfg_.limitRate[0];
        while (uLevel >= acc && level < cfg_.limitRate.size()) acc += cfg_.limitRate[level++];

        const auto bb = book_.getBestBid();
        const auto ba = book_.getBestAsk();
        const Price fairRound = static_cast<Price>(std::lround(fair_));

        double edge = limitTotal_;
        if (uType < edge) {
            // Buy limit at distance `level` below the best ask.
            const Price refAsk = ba ? *ba : (bb ? *bb + 1 : fairRound + 1);
            placeNoiseLimit(Side::BUY, refAsk - static_cast<Price>(level), level, uLife);
            return;
        }
        edge += limitTotal_;
        if (uType < edge) {
            const Price refBid = bb ? *bb : (ba ? *ba - 1 : fairRound - 1);
            placeNoiseLimit(Side::SELL, refBid + static_cast<Price>(level), level, uLife);
            return;
        }
        edge += cfg_.marketOrderRate;
        if (uType < edge) {
            taker(Agent::Noise, Side::BUY, std::nullopt, cfg_.noiseOrderSize);
            return;
        }
        edge += cfg_.marketOrderRate;
        if (uType < edge) {
            taker(Agent::Noise, Side::SELL, std::nullopt, cfg_.noiseOrderSize);
            return;
        }
        // Informed trader: trades only when the book is mispriced vs fair value.
        if (ba && static_cast<double>(*ba) <= fair_ - cfg_.informedEdgeTicks) {
            const Price limit = static_cast<Price>(std::floor(fair_ - cfg_.informedEdgeTicks));
            taker(Agent::Informed, Side::BUY, limit, cfg_.informedSize);
        } else if (bb && static_cast<double>(*bb) >= fair_ + cfg_.informedEdgeTicks) {
            const Price limit = static_cast<Price>(std::ceil(fair_ + cfg_.informedEdgeTicks));
            taker(Agent::Informed, Side::SELL, limit, cfg_.informedSize);
        }
    }

    // Market order (no limit) or IOC (with limit).
    void taker(Agent who, Side side, std::optional<Price> limit, Quantity qty) {
        const double preMid = mid();
        const OrderId id = newId(who);
        const OrderResult r = limit ? book_.addIOCOrder(id, side, *limit, qty, 0)
                                    : book_.addMarketOrder(id, side, qty, 0);
        for (const Trade& tr : r.trades) {
            const Agent maker = owner_[tr.makerOrderId];
            if (measuring()) out_.trades.push_back({t_, tr.price, tr.quantity, tr.takerSide, who, maker});
            if (maker == Agent::MarketMaker) onOwnFill(tr, who, preMid);
        }
    }

    void onOwnFill(const Trade& tr, Agent counterparty, double preMid) {
        auto it = std::find_if(own_.begin(), own_.end(), [&](const OwnOrder& o) { return o.id == tr.makerOrderId; });
        if (it == own_.end()) throw std::logic_error("fill on unknown market maker order");
        const Side mmSide = it->side;
        it->remaining -= tr.quantity;
        const bool partial = it->remaining > 0;
        if (!partial) own_.erase(it);
        mm_->onFill(mmSide, tr.price, tr.quantity);
        mm_->chargeFee(-cfg_.makerRebateTicks * cfg_.tickSize * tr.quantity);
        out_.mm.fills.push_back({t_, mmSide, tr.price, tr.quantity, counterparty, partial, preMid, fair_});
    }

    // Best price on a side ignoring the market maker's own orders.
    std::optional<Price> externalBest(Side side) const {
        const auto depth = side == Side::BUY ? book_.getBidDepth(32) : book_.getAskDepth(32);
        for (const auto& [p, q] : depth) {
            Quantity mine = 0;
            for (const auto& o : own_) {
                if (o.side == side && o.price == p) mine += o.remaining;
            }
            if (q > mine) return p;
        }
        return std::nullopt;
    }

    void cancelOwn(const std::function<bool(const OwnOrder&)>& pred) {
        for (auto it = own_.begin(); it != own_.end();) {
            if (pred(*it)) {
                book_.cancelOrder(it->id, 0);
                ++out_.mm.cancelsSent;
                it = own_.erase(it);
            } else {
                ++it;
            }
        }
    }

    void topUp(Side side, Price price) {
        Quantity resting = 0;
        for (const auto& o : own_) {
            if (o.side == side && o.price == price) resting += o.remaining;
        }
        if (resting >= cfg_.quoteSize) return;
        const OrderId id = newId(Agent::MarketMaker);
        const Quantity q = cfg_.quoteSize - resting;
        const auto r = book_.addLimitOrder(id, side, price, q, 0);
        if (!r.trades.empty() || r.status == OrderStatus::REJECTED) {
            throw std::logic_error("market maker quote crossed or was rejected");
        }
        own_.push_back({id, side, price, q});
        ++out_.mm.ordersSent;
    }

    void requote() {
        const auto eb = externalBest(Side::BUY);
        const auto ea = externalBest(Side::SELL);
        if (!eb || !ea) return; // no reference price: leave quotes as they are
        const double extMid = 0.5 * static_cast<double>(*eb + *ea);
        const double tau = std::clamp((cfg_.endTime() - t_) / cfg_.sessionLength, 0.0, 1.0);
        const MMQuote q = mm_->computeQuotes(extMid * cfg_.tickSize, tau);
        ++out_.mm.requotes;

        // Post-only: never cross the rest of the market.
        std::optional<Price> bid, ask;
        if (q.bidQty > 0) bid = std::min(q.bidPrice, *ea - 1);
        if (q.askQty > 0) ask = std::max(q.askPrice, *eb + 1);

        // Cancel everything at a stale price first, then add, so a new bid can
        // never trade against our own old ask. Orders already at the target
        // price keep their queue position.
        cancelOwn([&](const OwnOrder& o) {
            const auto& target = o.side == Side::BUY ? bid : ask;
            return !target || o.price != *target;
        });
        if (bid) topUp(Side::BUY, *bid);
        if (ask) topUp(Side::SELL, *ask);

        if (bid && ask) {
            sumHalfSpread_ += 0.5 * static_cast<double>(*ask - *bid);
            ++nHalfSpread_;
        }
        if (bid) { sumDist_ += extMid - static_cast<double>(*bid); ++nDist_; }
        if (ask) { sumDist_ += static_cast<double>(*ask) - extMid; ++nDist_; }
    }

    void record() {
        MarketSample s;
        s.t = t_;
        s.fairTicks = fair_;
        const auto bb = book_.getBestBid();
        const auto ba = book_.getBestAsk();
        s.oneSided = !(bb && ba);
        s.restingOrders = book_.getOrderCount();
        if (bb && ba) {
            s.crossed = *bb >= *ba;
            s.spreadTicks = static_cast<double>(*ba - *bb);
            for (int k = 0; k < 5; ++k) {
                s.bidDepth[k] = book_.getVolumeAtPrice(Side::BUY, *bb - k);
                s.askDepth[k] = book_.getVolumeAtPrice(Side::SELL, *ba + k);
            }
        }
        s.midTicks = mid();
        if (mm_) {
            s.mmInventory = mm_->inventory();
            s.mmPnLMid = mm_->pnl(s.midTicks * cfg_.tickSize);
            for (const auto& o : own_) {
                if (o.side == Side::BUY) s.mmBid = std::max(s.mmBid, o.price);
                else s.mmAsk = s.mmAsk ? std::min(s.mmAsk, o.price) : o.price;
            }
        }
        out_.samples.push_back(s);
    }

    void finishMarketMaker() {
        MMPathResult& r = out_.mm;
        r.active = true;
        cancelOwn([](const OwnOrder&) { return true; });

        const double midT = mid();
        r.terminalInventory = mm_->inventory();
        r.pnlMarkToMid = mm_->pnl(midT * cfg_.tickSize);
        r.pnlMarkToFair = mm_->pnl(fair_ * cfg_.tickSize);

        // Flatten with one market order into the book as it stands at T.
        if (r.terminalInventory != 0) {
            const Side side = r.terminalInventory > 0 ? Side::SELL : Side::BUY;
            const auto qty = static_cast<Quantity>(std::llabs(r.terminalInventory));
            const OrderResult res = book_.addMarketOrder(newId(Agent::MarketMaker), side, qty, 0);
            Price last = side == Side::SELL ? static_cast<Price>(std::floor(midT)) : static_cast<Price>(std::ceil(midT));
            for (const Trade& tr : res.trades) {
                mm_->onFill(side, tr.price, tr.quantity);
                mm_->chargeFee(cfg_.takerFeeTicks * cfg_.tickSize * tr.quantity);
                last = tr.price;
            }
            r.unliquidated = mm_->inventory();
            if (r.unliquidated != 0) {
                // Book too thin: value the rest 5 ticks beyond the last fill.
                const double px = static_cast<double>(last + (side == Side::SELL ? -5 : 5));
                const auto rest = static_cast<Quantity>(std::llabs(r.unliquidated));
                mm_->onFill(side, static_cast<Price>(px), rest);
                mm_->chargeFee(cfg_.takerFeeTicks * cfg_.tickSize * rest);
            }
        }
        r.pnlLiquidated = mm_->pnl(midT * cfg_.tickSize);
        r.liquidationCost = r.pnlMarkToMid - r.pnlLiquidated;
        r.netFees = mm_->netFees();

        // Path statistics from the sampling grid.
        const auto& s = out_.samples;
        if (!s.empty()) {
            double sum = 0.0, sumSq = 0.0, peak = s.front().mmPnLMid;
            r.minInventory = r.maxInventory = s.front().mmInventory;
            for (const auto& x : s) {
                const double q = static_cast<double>(x.mmInventory);
                sum += q;
                sumSq += q * q;
                r.minInventory = std::min(r.minInventory, x.mmInventory);
                r.maxInventory = std::max(r.maxInventory, x.mmInventory);
                peak = std::max(peak, x.mmPnLMid);
                r.maxDrawdown = std::max(r.maxDrawdown, peak - x.mmPnLMid);
            }
            const double n = static_cast<double>(s.size());
            const double mean = sum / n;
            r.inventoryStdDev = std::sqrt(std::max(0.0, sumSq / n - mean * mean));
        }
        r.meanQuotedHalfSpreadTicks = nHalfSpread_ ? sumHalfSpread_ / static_cast<double>(nHalfSpread_) : 0.0;
        r.meanQuoteDistanceTicks = nDist_ ? sumDist_ / static_cast<double>(nDist_) : 0.0;
    }

    const OrderFlowConfig& cfg_;
    IMarketMaker* mm_;
    SimRng bg_;
    SimRng fv_;
    FastOrderBook book_;
    double limitTotal_{0.0};
    double totalRate_{0.0};

    double t_{0.0};
    double fair_{0.0};
    double lastMid_{0.0};
    OrderId nextId_{1};
    std::vector<Agent> owner_;
    using CancelEntry = std::pair<double, OrderId>;
    std::priority_queue<CancelEntry, std::vector<CancelEntry>, std::greater<>> cancels_;
    std::vector<OwnOrder> own_;

    double sumHalfSpread_{0.0};
    uint64_t nHalfSpread_{0};
    double sumDist_{0.0};
    uint64_t nDist_{0};

    PathResult out_;
};

size_t stepsFor(double minutes, double sampleInterval) {
    return std::max<size_t>(1, static_cast<size_t>(std::lround(minutes / sampleInterval)));
}

} // namespace

PathResult OrderFlowSimulator::runPath(IMarketMaker* mm, uint64_t seed) const {
    PathRunner runner(cfg_, mm, seed);
    return runner.run();
}

// ---------------------------------------------------------------------------
// Analysis
// ---------------------------------------------------------------------------

MarketStats computeMarketStats(const std::vector<PathResult>& paths, double sampleInterval) {
    MarketStats st;
    size_t nSamples = 0, nTwoSided = 0, nOneTick = 0, nOneSided = 0, nCrossed = 0;
    double spreadSum = 0.0;
    double depthSum[5]{};
    double trades = 0.0, volume = 0.0, informedVol = 0.0;
    double midVar = 0.0, fairVar = 0.0;
    size_t nRet = 0;
    double teSum = 0.0, teSq = 0.0;
    double ac0 = 0.0, ac1 = 0.0;
    const size_t step = stepsFor(1.0, sampleInterval);

    for (const auto& p : paths) {
        for (const auto& s : p.samples) {
            ++nSamples;
            if (s.oneSided) { ++nOneSided; continue; }
            ++nTwoSided;
            if (s.crossed) ++nCrossed;
            spreadSum += s.spreadTicks;
            if (s.spreadTicks == 1.0) ++nOneTick;
            for (int k = 0; k < 5; ++k) depthSum[k] += 0.5 * (s.bidDepth[k] + s.askDepth[k]);
            const double te = s.midTicks - s.fairTicks;
            teSum += te;
            teSq += te * te;
        }
        for (size_t i = step; i < p.samples.size(); i += step) {
            const double dm = p.samples[i].midTicks - p.samples[i - step].midTicks;
            const double df = p.samples[i].fairTicks - p.samples[i - step].fairTicks;
            midVar += dm * dm;
            fairVar += df * df;
            ++nRet;
        }
        for (const auto& tr : p.trades) {
            trades += 1.0;
            volume += tr.qty;
            if (tr.taker == Agent::Informed) informedVol += tr.qty;
        }
        for (size_t i = 2; i < p.trades.size(); ++i) {
            const double d1 = static_cast<double>(p.trades[i - 1].price - p.trades[i - 2].price);
            const double d2 = static_cast<double>(p.trades[i].price - p.trades[i - 1].price);
            ac0 += d1 * d1;
            ac1 += d1 * d2;
        }
        if (!p.samples.empty()) st.minutes += p.samples.back().t - p.samples.front().t;
    }
    if (nTwoSided) {
        st.meanSpreadTicks = spreadSum / static_cast<double>(nTwoSided);
        st.fracSpreadOneTick = static_cast<double>(nOneTick) / static_cast<double>(nTwoSided);
        st.fracCrossed = static_cast<double>(nCrossed) / static_cast<double>(nTwoSided);
        for (int k = 0; k < 5; ++k) st.meanDepth[k] = depthSum[k] / static_cast<double>(nTwoSided);
        const double m = teSum / static_cast<double>(nTwoSided);
        st.trackingErrorTicks = std::sqrt(std::max(0.0, teSq / static_cast<double>(nTwoSided) - m * m));
    }
    if (nSamples) st.fracOneSided = static_cast<double>(nOneSided) / static_cast<double>(nSamples);
    const double stepMinutes = static_cast<double>(step) * sampleInterval;
    if (nRet) {
        st.midVolPerSqrtMin = std::sqrt(midVar / static_cast<double>(nRet) / stepMinutes);
        st.fairVolPerSqrtMin = std::sqrt(fairVar / static_cast<double>(nRet) / stepMinutes);
    }
    if (st.minutes > 0.0) st.tradesPerMinute = trades / st.minutes;
    if (trades > 0.0) st.meanTradeSize = volume / trades;
    if (volume > 0.0) st.informedVolumeShare = informedVol / volume;
    if (ac0 > 0.0) st.tradeReturnAutocorr1 = ac1 / ac0;
    return st;
}

MarkoutStats computeMarkouts(const PathResult& path, double sampleInterval) {
    MarkoutStats m;
    const auto& s = path.samples;
    if (s.empty()) return m;
    const double t0 = s.front().t;
    auto midAt = [&](double t) {
        const double idx = std::ceil((t - t0) / sampleInterval - 1e-9);
        const size_t i = static_cast<size_t>(std::clamp(idx, 0.0, static_cast<double>(s.size() - 1)));
        return s[i].midTicks;
    };
    double partialFills = 0.0, nFills = 0.0, informedVol = 0.0;
    for (const auto& f : path.mm.fills) {
        const double sign = f.side == Side::BUY ? 1.0 : -1.0;
        const double q = f.qty;
        const double px = static_cast<double>(f.price);
        m.volume += q;
        m.edgeVsMidTicks += q * sign * (f.midTicks - px);
        m.markout1mTicks += q * sign * (midAt(f.t + 1.0) - px);
        m.markout5mTicks += q * sign * (midAt(f.t + 5.0) - px);
        m.edgeVsFairTicks += q * sign * (f.fairTicks - px);
        if (f.counterparty == Agent::Informed) informedVol += q;
        nFills += 1.0;
        if (f.partial) partialFills += 1.0;
    }
    if (m.volume > 0.0) {
        m.edgeVsMidTicks /= m.volume;
        m.markout1mTicks /= m.volume;
        m.markout5mTicks /= m.volume;
        m.edgeVsFairTicks /= m.volume;
        m.informedVolumeShare = informedVol / m.volume;
    }
    if (nFills > 0.0) m.partialFillShare = partialFills / nFills;
    return m;
}

std::vector<IntensityPoint> estimateFillIntensity(
    const std::vector<PathResult>& paths, const std::vector<double>& deltasTicks,
    double horizonMinutes, double startEveryMinutes) {

    std::vector<double> hits(deltasTicks.size(), 0.0), exposure(deltasTicks.size(), 0.0);
    for (const auto& p : paths) {
        if (p.samples.size() < 2) continue;
        const double dt = p.samples[1].t - p.samples[0].t;
        const size_t stride = std::max<size_t>(1, static_cast<size_t>(std::lround(startEveryMinutes / dt)));
        const double tLast = p.samples.back().t;
        for (size_t i = 0; i < p.samples.size(); i += stride) {
            const double t0 = p.samples[i].t;
            const double m0 = p.samples[i].midTicks;
            const double horizon = std::min(horizonMinutes, tLast - t0);
            if (horizon <= 0.0) continue;
            auto first = std::upper_bound(p.trades.begin(), p.trades.end(), t0,
                                          [](double t, const TradeRecord& tr) { return t < tr.t; });
            for (size_t d = 0; d < deltasTicks.size(); ++d) {
                const double askLevel = m0 + deltasTicks[d];
                const double bidLevel = m0 - deltasTicks[d];
                double askHit = kInf, bidHit = kInf;
                for (auto it = first; it != p.trades.end() && it->t <= t0 + horizon; ++it) {
                    const double px = static_cast<double>(it->price);
                    if (askHit == kInf && it->takerSide == Side::BUY && px >= askLevel - 1e-9) askHit = it->t;
                    if (bidHit == kInf && it->takerSide == Side::SELL && px <= bidLevel + 1e-9) bidHit = it->t;
                    if (askHit != kInf && bidHit != kInf) break;
                }
                for (double h : {askHit, bidHit}) {
                    if (h != kInf) { hits[d] += 1.0; exposure[d] += h - t0; }
                    else exposure[d] += horizon;
                }
            }
        }
    }
    std::vector<IntensityPoint> out;
    for (size_t d = 0; d < deltasTicks.size(); ++d) {
        out.push_back({deltasTicks[d], exposure[d] > 0.0 ? hits[d] / exposure[d] : 0.0,
                       static_cast<uint64_t>(hits[d])});
    }
    return out;
}

IntensityFit fitExponentialIntensity(const std::vector<IntensityPoint>& pts, uint64_t minHits) {
    double sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
    size_t n = 0;
    for (const auto& p : pts) {
        if (p.hits < minHits || p.lambda <= 0.0) continue;
        const double x = p.deltaTicks, y = std::log(p.lambda);
        sx += x; sy += y; sxx += x * x; sxy += x * y;
        ++n;
    }
    IntensityFit fit;
    fit.pointsUsed = n;
    if (n < 2) return fit;
    const double dn = static_cast<double>(n);
    const double slope = (dn * sxy - sx * sy) / (dn * sxx - sx * sx);
    const double intercept = (sy - slope * sx) / dn;
    fit.kPerTick = -slope;
    fit.A = std::exp(intercept);
    return fit;
}

double estimateMidVolatility(const std::vector<PathResult>& paths, double sampleInterval, double stepMinutes) {
    const size_t step = stepsFor(stepMinutes, sampleInterval);
    double var = 0.0;
    size_t n = 0;
    for (const auto& p : paths) {
        for (size_t i = step; i < p.samples.size(); i += step) {
            const double d = p.samples[i].midTicks - p.samples[i - step].midTicks;
            var += d * d;
            ++n;
        }
    }
    return n ? std::sqrt(var / static_cast<double>(n) / (static_cast<double>(step) * sampleInterval)) : 0.0;
}

} // namespace lob
