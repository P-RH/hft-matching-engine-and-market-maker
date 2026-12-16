#pragma once

#include "Common.hpp"
#include <cmath>
#include <algorithm>
#include <string>

namespace lob {

struct MMQuote {
    Price bidPrice{0};
    Price askPrice{0};
    Quantity bidQty{1};
    Quantity askQty{1};
    double reservationPrice{0.0};
    double halfSpread{0.0};
};

class IMarketMaker {
public:
    virtual ~IMarketMaker() = default;

    virtual std::string name() const = 0;
    virtual MMQuote computeQuotes(double midPrice, double timeFractionRemaining) = 0;
    virtual void onFill(Side side, Price price, Quantity qty) = 0;

    [[nodiscard]] double cash() const noexcept { return cash_; }
    [[nodiscard]] int64_t inventory() const noexcept { return inventory_; }
    [[nodiscard]] double pnl(double currentMidPrice) const noexcept {
        return cash_ + static_cast<double>(inventory_) * currentMidPrice;
    }
    [[nodiscard]] uint64_t fillCount() const noexcept { return fillCount_; }
    [[nodiscard]] double volumeTraded() const noexcept { return volumeTraded_; }
    [[nodiscard]] double netFees() const noexcept { return netFees_; }

    // Exchange fees (positive) or rebates (negative), in dollars.
    void chargeFee(double dollars) noexcept {
        cash_ -= dollars;
        netFees_ += dollars;
    }

    virtual void reset() {
        netFees_ = 0.0;
        cash_ = 0.0;
        inventory_ = 0;
        fillCount_ = 0;
        volumeTraded_ = 0.0;
    }

protected:
    double cash_{0.0};
    int64_t inventory_{0};
    uint64_t fillCount_{0};
    double volumeTraded_{0.0};
    double netFees_{0.0};
};

// Avellaneda-Stoikov Market Maker
class AvellanedaStoikovMarketMaker : public IMarketMaker {
public:
    struct Params {
        double gamma{0.1};      // Risk aversion parameter
        double sigma{1.5};      // Asset price volatility
        double T{1.0};          // Terminal time horizon
        double k{1.5};          // Order arrival intensity decay parameter
        double A{140.0};        // Order arrival base intensity
        int64_t maxInventory{20}; // Hard inventory safety bound (if reached, stops quoting that side)
        double tickSize{0.01};  // Tick size in dollars ($0.01 = 1 cent)
    };

    AvellanedaStoikovMarketMaker() : params_{} {}
    explicit AvellanedaStoikovMarketMaker(Params params)
        : params_(params) {}

    std::string name() const override {
        return "Avellaneda-Stoikov Quoter";
    }

    MMQuote computeQuotes(double midPrice, double timeFractionRemaining) override {
        MMQuote quote;

        double tau = std::max(timeFractionRemaining * params_.T, 1e-4);

        // 1. Reservation Price: r(s, q, t) = s - q * gamma * sigma^2 * (T - t)
        double reservation = midPrice - static_cast<double>(inventory_) * params_.gamma * (params_.sigma * params_.sigma) * tau;
        quote.reservationPrice = reservation;

        // 2. Optimal Total Spread: delta_a + delta_b = gamma * sigma^2 * (T - t) + (2 / gamma) * ln(1 + gamma / k)
        double halfSpread = optimalHalfSpread(timeFractionRemaining);
        quote.halfSpread = halfSpread;

        // 3. Quotes centered around reservation price:
        // r_a = reservation + halfSpread
        // r_b = reservation - halfSpread
        double askFloat = reservation + halfSpread;
        double bidFloat = reservation - halfSpread;

        // Discretize to ticks (cents)
        // Ensure ask is strictly greater than bid and minimum spread is at least 1 tick
        Price askTicks = static_cast<Price>(std::ceil(askFloat / params_.tickSize));
        Price bidTicks = static_cast<Price>(std::floor(bidFloat / params_.tickSize));

        if (askTicks <= bidTicks) {
            askTicks = bidTicks + 1;
        }

        quote.bidPrice = bidTicks;
        quote.askPrice = askTicks;
        quote.bidQty = 1;
        quote.askQty = 1;

        // Inventory limit controls
        if (inventory_ >= params_.maxInventory) {
            quote.bidQty = 0; // Stop buying if max long
        }
        if (inventory_ <= -params_.maxInventory) {
            quote.askQty = 0; // Stop selling if max short
        }

        lastQuote_ = quote;
        return quote;
    }

    void onFill(Side side, Price price, Quantity qty) override {
        double executedPriceDollars = static_cast<double>(price) * params_.tickSize;
        if (side == Side::BUY) {
            // MM bought
            inventory_ += qty;
            cash_ -= executedPriceDollars * qty;
        } else {
            // MM sold
            inventory_ -= qty;
            cash_ += executedPriceDollars * qty;
        }
        ++fillCount_;
        volumeTraded_ += qty;
    }

    // Half-spread the model quotes at time-fraction-remaining `tau` (before
    // tick rounding). It depends only on time, not on inventory.
    [[nodiscard]] double optimalHalfSpread(double timeFractionRemaining) const noexcept {
        double tau = std::max(timeFractionRemaining * params_.T, 1e-4);
        return 0.5 * (params_.gamma * (params_.sigma * params_.sigma) * tau
                      + (2.0 / params_.gamma) * std::log(1.0 + params_.gamma / params_.k));
    }

    // Time-average of optimalHalfSpread over a horizon discretised into
    // numSteps steps, i.e. exactly the steps the simulator quotes at. Used to
    // give the naive baseline the same average spread, so the comparison
    // isolates the effect of inventory skew rather than spread width.
    [[nodiscard]] double meanHalfSpread(size_t numSteps) const noexcept {
        if (numSteps == 0) return optimalHalfSpread(1.0);
        double sum = 0.0;
        for (size_t i = 0; i < numSteps; ++i) {
            sum += optimalHalfSpread(1.0 - static_cast<double>(i) / static_cast<double>(numSteps));
        }
        return sum / static_cast<double>(numSteps);
    }

    const Params& params() const noexcept { return params_; }
    const MMQuote& lastQuote() const noexcept { return lastQuote_; }

private:
    Params params_;
    MMQuote lastQuote_{};
};

// Naive Constant Fixed-Spread Market Maker
class NaiveFixedSpreadMarketMaker : public IMarketMaker {
public:
    struct Params {
        double fixedHalfSpread{0.05}; // Constant half spread in dollars. The simulation sets this
                                      // explicitly (matched to AS, plus a sweep).
        int64_t maxInventory{20};     // Max inventory limit
        double tickSize{0.01};        // Tick size ($0.01)
    };

    NaiveFixedSpreadMarketMaker() : params_{} {}
    explicit NaiveFixedSpreadMarketMaker(Params params)
        : params_(params) {}

    std::string name() const override {
        return "Naive Fixed-Spread Quoter";
    }

    MMQuote computeQuotes(double midPrice, [[maybe_unused]] double timeFractionRemaining) override {
        MMQuote quote;
        quote.reservationPrice = midPrice;
        quote.halfSpread = params_.fixedHalfSpread;

        double askFloat = midPrice + params_.fixedHalfSpread;
        double bidFloat = midPrice - params_.fixedHalfSpread;

        Price askTicks = static_cast<Price>(std::ceil(askFloat / params_.tickSize));
        Price bidTicks = static_cast<Price>(std::floor(bidFloat / params_.tickSize));

        if (askTicks <= bidTicks) {
            askTicks = bidTicks + 1;
        }

        quote.bidPrice = bidTicks;
        quote.askPrice = askTicks;
        quote.bidQty = 1;
        quote.askQty = 1;

        if (inventory_ >= params_.maxInventory) {
            quote.bidQty = 0;
        }
        if (inventory_ <= -params_.maxInventory) {
            quote.askQty = 0;
        }

        lastQuote_ = quote;
        return quote;
    }

    void onFill(Side side, Price price, Quantity qty) override {
        double executedPriceDollars = static_cast<double>(price) * params_.tickSize;
        if (side == Side::BUY) {
            inventory_ += qty;
            cash_ -= executedPriceDollars * qty;
        } else {
            inventory_ -= qty;
            cash_ += executedPriceDollars * qty;
        }
        ++fillCount_;
        volumeTraded_ += qty;
    }

    const Params& params() const noexcept { return params_; }

private:
    Params params_;
    MMQuote lastQuote_{};
};

} // namespace lob
