#include "FastOrderBook.hpp"
#include <algorithm>
#include <limits>

namespace lob {

namespace {
PriceBand validatedBand(PriceBand band) {
    band.validate();
    if (band.maxPrice - band.minPrice >= FastOrderBook::MAX_BAND_WIDTH) {
        throw std::invalid_argument("FastOrderBook price band is wider than MAX_BAND_WIDTH");
    }
    return band;
}
} // namespace

FastOrderBook::FastOrderBook(PriceBand band)
    : priceBand_(validatedBand(band)), orderMap_(131072) {
    const size_t width = static_cast<size_t>(priceBand_.maxPrice - priceBand_.minPrice) + 1;
    const size_t numChunks = (width + CHUNK_SIZE - 1) / CHUNK_SIZE;
    // Only the chunk pointer table is allocated up front (8 bytes per chunk).
    bidChunks_.resize(numChunks);
    askChunks_.resize(numChunks);
    bidOccupied_.resize(width);
    askOccupied_.resize(width);
    fills_.reserve(INITIAL_FILL_CAPACITY);
}

FastPriceLevel* FastOrderBook::getLevel(std::vector<std::unique_ptr<FastPriceLevel[]>>& chunks, Price minPrice, Price price) {
    // Caller guarantees price is inside the band.
    const size_t idx = static_cast<size_t>(price - minPrice);
    const size_t chunkIdx = idx / CHUNK_SIZE;
    const size_t offset = idx % CHUNK_SIZE;

    auto& chunk = chunks[chunkIdx];
    if (!chunk) [[unlikely]] {
        chunk = std::make_unique<FastPriceLevel[]>(CHUNK_SIZE);
        const Price base = minPrice + static_cast<Price>(chunkIdx * CHUNK_SIZE);
        for (size_t o = 0; o < CHUNK_SIZE; ++o) {
            chunk[o].price = base + static_cast<Price>(o);
        }
    }
    return &chunk[offset];
}

const FastPriceLevel* FastOrderBook::findLevel(const std::vector<std::unique_ptr<FastPriceLevel[]>>& chunks, Price minPrice, Price price) noexcept {
    if (price < minPrice) return nullptr;
    const size_t idx = static_cast<size_t>(price - minPrice);
    const size_t chunkIdx = idx / CHUNK_SIZE;
    if (chunkIdx >= chunks.size() || !chunks[chunkIdx]) return nullptr;
    return &chunks[chunkIdx][idx % CHUNK_SIZE];
}

size_t FastOrderBook::allocatedLadderChunks() const noexcept {
    size_t n = 0;
    for (const auto& c : bidChunks_) n += (c != nullptr);
    for (const auto& c : askChunks_) n += (c != nullptr);
    return n;
}

void FastOrderBook::clear() {
    FastPriceLevel* currBid = bestBidLevel_;
    while (currBid) {
        Order* order = currBid->head;
        while (order) {
            Order* next = order->next;
            orderPool_.deallocate(order);
            order = next;
        }
        currBid->head = nullptr;
        currBid->tail = nullptr;
        currBid->totalVolume = 0;
        currBid->orderCount = 0;
        bidOccupied_.reset(ladderIndex(currBid->price));
        FastPriceLevel* nextLevel = currBid->nextActive;
        currBid->prevActive = nullptr;
        currBid->nextActive = nullptr;
        currBid = nextLevel;
    }
    bestBidLevel_ = nullptr;

    FastPriceLevel* currAsk = bestAskLevel_;
    while (currAsk) {
        Order* order = currAsk->head;
        while (order) {
            Order* next = order->next;
            orderPool_.deallocate(order);
            order = next;
        }
        currAsk->head = nullptr;
        currAsk->tail = nullptr;
        currAsk->totalVolume = 0;
        currAsk->orderCount = 0;
        askOccupied_.reset(ladderIndex(currAsk->price));
        FastPriceLevel* nextLevel = currAsk->nextActive;
        currAsk->prevActive = nullptr;
        currAsk->nextActive = nullptr;
        currAsk = nextLevel;
    }
    bestAskLevel_ = nullptr;

    orderMap_.clear();
    orderPool_.reset();
    totalBidVolume_ = 0;
    totalAskVolume_ = 0;
    fills_.clear();
    lastAcceptedId_ = INVALID_ORDER_ID;
}

FastPriceLevel* FastOrderBook::bidLevelAt(size_t idx) noexcept {
    return &bidChunks_[idx / CHUNK_SIZE][idx % CHUNK_SIZE];
}

FastPriceLevel* FastOrderBook::askLevelAt(size_t idx) noexcept {
    return &askChunks_[idx / CHUNK_SIZE][idx % CHUNK_SIZE];
}

// Active levels form a doubly linked list sorted best-first. A new level is
// linked directly after its nearest better neighbour, which the occupancy
// bitmap finds in O(log64 N) however many levels are active.
void FastOrderBook::insertActiveBidLevel(FastPriceLevel* level) {
    const size_t idx = ladderIndex(level->price);
    const size_t better = bidOccupied_.findNext(idx + 1); // lowest active bid above this price
    if (better == LevelBitmap::npos) {
        level->prevActive = nullptr;
        level->nextActive = bestBidLevel_;
        if (bestBidLevel_) bestBidLevel_->prevActive = level;
        bestBidLevel_ = level;
    } else {
        FastPriceLevel* prev = bidLevelAt(better);
        level->prevActive = prev;
        level->nextActive = prev->nextActive;
        if (prev->nextActive) prev->nextActive->prevActive = level;
        prev->nextActive = level;
    }
    bidOccupied_.set(idx);
}

void FastOrderBook::insertActiveAskLevel(FastPriceLevel* level) {
    const size_t idx = ladderIndex(level->price);
    const size_t better = idx == 0 ? LevelBitmap::npos : askOccupied_.findPrev(idx - 1); // highest active ask below
    if (better == LevelBitmap::npos) {
        level->prevActive = nullptr;
        level->nextActive = bestAskLevel_;
        if (bestAskLevel_) bestAskLevel_->prevActive = level;
        bestAskLevel_ = level;
    } else {
        FastPriceLevel* prev = askLevelAt(better);
        level->prevActive = prev;
        level->nextActive = prev->nextActive;
        if (prev->nextActive) prev->nextActive->prevActive = level;
        prev->nextActive = level;
    }
    askOccupied_.set(idx);
}

void FastOrderBook::removeActiveBidLevel(FastPriceLevel* level) {
    if (level->prevActive) {
        level->prevActive->nextActive = level->nextActive;
    } else {
        bestBidLevel_ = level->nextActive;
    }
    if (level->nextActive) {
        level->nextActive->prevActive = level->prevActive;
    }
    level->prevActive = nullptr;
    level->nextActive = nullptr;
    bidOccupied_.reset(ladderIndex(level->price));
}

void FastOrderBook::removeActiveAskLevel(FastPriceLevel* level) {
    if (level->prevActive) {
        level->prevActive->nextActive = level->nextActive;
    } else {
        bestAskLevel_ = level->nextActive;
    }
    if (level->nextActive) {
        level->nextActive->prevActive = level->prevActive;
    }
    level->prevActive = nullptr;
    level->nextActive = nullptr;
    askOccupied_.reset(ladderIndex(level->price));
}

bool FastOrderBook::hasOrder(OrderId id) const {
    return orderMap_.find(id) != nullptr;
}

std::optional<Price> FastOrderBook::getBestBid() const {
    if (!bestBidLevel_) return std::nullopt;
    return bestBidLevel_->price;
}

std::optional<Price> FastOrderBook::getBestAsk() const {
    if (!bestAskLevel_) return std::nullopt;
    return bestAskLevel_->price;
}

Quantity FastOrderBook::getVolumeAtPrice(Side side, Price price) const {
    if (!priceBand_.contains(price)) return 0;
    const FastPriceLevel* level = (side == Side::BUY)
        ? findLevel(bidChunks_, priceBand_.minPrice, price)
        : findLevel(askChunks_, priceBand_.minPrice, price);
    return level ? level->totalVolume : 0;
}

Quantity FastOrderBook::getTotalBidVolume() const {
    return totalBidVolume_;
}

Quantity FastOrderBook::getTotalAskVolume() const {
    return totalAskVolume_;
}

size_t FastOrderBook::getOrderCount() const {
    return orderMap_.size();
}

std::vector<std::pair<Price, Quantity>> FastOrderBook::getBidDepth(size_t maxLevels) const {
    std::vector<std::pair<Price, Quantity>> depth;
    depth.reserve(maxLevels);
    FastPriceLevel* curr = bestBidLevel_;
    while (curr && depth.size() < maxLevels) {
        if (curr->totalVolume > 0) {
            depth.emplace_back(curr->price, curr->totalVolume);
        }
        curr = curr->nextActive;
    }
    return depth;
}

std::vector<std::pair<Price, Quantity>> FastOrderBook::getAskDepth(size_t maxLevels) const {
    std::vector<std::pair<Price, Quantity>> depth;
    depth.reserve(maxLevels);
    FastPriceLevel* curr = bestAskLevel_;
    while (curr && depth.size() < maxLevels) {
        if (curr->totalVolume > 0) {
            depth.emplace_back(curr->price, curr->totalVolume);
        }
        curr = curr->nextActive;
    }
    return depth;
}

OrderResult FastOrderBook::addLimitOrder(OrderId id, Side side, Price price, Quantity qty, Timestamp ts) {
    return processOrder(id, side, OrderType::LIMIT, price, qty, ts);
}

OrderResult FastOrderBook::addMarketOrder(OrderId id, Side side, Quantity qty, Timestamp ts) {
    return processOrder(id, side, OrderType::MARKET, 0, qty, ts);
}

OrderResult FastOrderBook::addIOCOrder(OrderId id, Side side, Price price, Quantity qty, Timestamp ts) {
    return processOrder(id, side, OrderType::IOC, price, qty, ts);
}

OrderResult FastOrderBook::processOrder(OrderId id, Side side, OrderType type, Price price, Quantity qty, Timestamp ts) {
    OrderResult result;
    result.orderId = id;
    result.originalQuantity = qty;
    fills_.clear();

    // Reject: reserved id 0, zero quantity, or a priced order outside the band.
    if (id == INVALID_ORDER_ID || qty == 0 ||
        ((type == OrderType::LIMIT || type == OrderType::IOC) && !priceBand_.contains(price))) {
        result.status = OrderStatus::REJECTED;
        return result;
    }

    // Ids must increase (see Common.hpp). This also rejects every duplicate of
    // a resting order, since a resting order's id is <= lastAcceptedId_.
    if (id <= lastAcceptedId_) {
        result.status = OrderStatus::REJECTED;
        return result;
    }
    lastAcceptedId_ = id;

    Quantity remainingQty = qty;
    int64_t notional = 0;

    if (side == Side::BUY) {
        matchAgainstAsks(id, price, remainingQty, notional, type, ts);
    } else {
        matchAgainstBids(id, price, remainingQty, notional, type, ts);
    }

    result.filledQuantity = qty - remainingQty;
    result.remainingQuantity = remainingQty;
    result.executedNotional = notional;
    result.trades = std::span<const Trade>(fills_.data(), fills_.size());
    if (result.filledQuantity > 0) {
        result.executedAvgPrice = static_cast<double>(notional) / static_cast<double>(result.filledQuantity);
    }

    if (remainingQty == 0) {
        result.status = OrderStatus::FILLED;
    } else if (result.filledQuantity > 0) {
        result.status = OrderStatus::PARTIALLY_FILLED;
    } else {
        if (type == OrderType::LIMIT) {
            result.status = OrderStatus::NEW;
        } else {
            result.status = OrderStatus::CANCELLED;
        }
    }

    if (type == OrderType::LIMIT && remainingQty > 0) {
        Order* order = orderPool_.allocate();
        order->id = id;
        order->price = price;
        order->quantity = remainingQty;
        order->initialQuantity = qty;
        order->side = side;
        order->type = type;
        order->timestamp = ts;
        order->prev = nullptr;
        order->next = nullptr;

        if (side == Side::BUY) {
            FastPriceLevel* level = getLevel(bidChunks_, priceBand_.minPrice, price);
            bool wasEmpty = level->empty();
            level->append(order);
            totalBidVolume_ += remainingQty;
            if (wasEmpty) {
                insertActiveBidLevel(level);
            }
        } else {
            FastPriceLevel* level = getLevel(askChunks_, priceBand_.minPrice, price);
            bool wasEmpty = level->empty();
            level->append(order);
            totalAskVolume_ += remainingQty;
            if (wasEmpty) {
                insertActiveAskLevel(level);
            }
        }
        orderMap_.insert(id, order);
    }

    return result;
}

void FastOrderBook::matchAgainstAsks(OrderId takerId, Price takerPrice, Quantity& remainingQty, int64_t& notional, OrderType type, Timestamp ts) {
    while (remainingQty > 0 && bestAskLevel_ != nullptr) {
        FastPriceLevel* bestAsk = bestAskLevel_;
        if (type != OrderType::MARKET && bestAsk->price > takerPrice) {
            break;
        }

        Order* makerOrder = bestAsk->head;
        while (remainingQty > 0 && makerOrder != nullptr) {
            Quantity matchQty = std::min(remainingQty, makerOrder->quantity);

            Trade trade{
                .makerOrderId = makerOrder->id,
                .takerOrderId = takerId,
                .price = makerOrder->price,
                .quantity = matchQty,
                .timestamp = ts,
                .takerSide = Side::BUY
            };
            fills_.push_back(trade);
            notional += static_cast<int64_t>(trade.price) * matchQty;
            if (tradeListener_) {
                tradeListener_(trade);
            }

            remainingQty -= matchQty;
            makerOrder->quantity -= matchQty;
            bestAsk->totalVolume -= matchQty;
            totalAskVolume_ -= matchQty;

            Order* nextOrder = makerOrder->next;
            if (makerOrder->quantity == 0) {
                orderMap_.erase(makerOrder->id);
                bestAsk->remove(makerOrder);
                orderPool_.deallocate(makerOrder);
            } else {
                break;
            }
            makerOrder = nextOrder;
        }

        if (bestAsk->empty()) {
            removeActiveAskLevel(bestAsk);
        }
    }
}

void FastOrderBook::matchAgainstBids(OrderId takerId, Price takerPrice, Quantity& remainingQty, int64_t& notional, OrderType type, Timestamp ts) {
    while (remainingQty > 0 && bestBidLevel_ != nullptr) {
        FastPriceLevel* bestBid = bestBidLevel_;
        if (type != OrderType::MARKET && bestBid->price < takerPrice) {
            break;
        }

        Order* makerOrder = bestBid->head;
        while (remainingQty > 0 && makerOrder != nullptr) {
            Quantity matchQty = std::min(remainingQty, makerOrder->quantity);

            Trade trade{
                .makerOrderId = makerOrder->id,
                .takerOrderId = takerId,
                .price = makerOrder->price,
                .quantity = matchQty,
                .timestamp = ts,
                .takerSide = Side::SELL
            };
            fills_.push_back(trade);
            notional += static_cast<int64_t>(trade.price) * matchQty;
            if (tradeListener_) {
                tradeListener_(trade);
            }

            remainingQty -= matchQty;
            makerOrder->quantity -= matchQty;
            bestBid->totalVolume -= matchQty;
            totalBidVolume_ -= matchQty;

            Order* nextOrder = makerOrder->next;
            if (makerOrder->quantity == 0) {
                orderMap_.erase(makerOrder->id);
                bestBid->remove(makerOrder);
                orderPool_.deallocate(makerOrder);
            } else {
                break;
            }
            makerOrder = nextOrder;
        }

        if (bestBid->empty()) {
            removeActiveBidLevel(bestBid);
        }
    }
}

OrderResult FastOrderBook::cancelOrder(OrderId id, [[maybe_unused]] Timestamp ts) {
    OrderResult result;
    result.orderId = id;

    if (id == INVALID_ORDER_ID) {
        result.status = OrderStatus::REJECTED;
        return result;
    }

    Order** orderPtr = orderMap_.find(id);
    if (!orderPtr || !(*orderPtr)) {
        result.status = OrderStatus::REJECTED;
        return result;
    }

    Order* order = *orderPtr;
    FastPriceLevel* level = reinterpret_cast<FastPriceLevel*>(order->parentLevel);
    Quantity cancelledQty = order->quantity;

    if (order->side == Side::BUY) {
        totalBidVolume_ -= cancelledQty;
    } else {
        totalAskVolume_ -= cancelledQty;
    }

    level->remove(order);
    if (level->empty()) {
        if (order->side == Side::BUY) {
            removeActiveBidLevel(level);
        } else {
            removeActiveAskLevel(level);
        }
    }

    orderPool_.deallocate(order);
    orderMap_.erase(id);

    result.status = OrderStatus::CANCELLED;
    result.filledQuantity = 0;
    result.remainingQuantity = cancelledQty;
    return result;
}

} // namespace lob
