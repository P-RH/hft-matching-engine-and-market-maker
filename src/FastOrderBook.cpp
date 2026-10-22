#include "FastOrderBook.hpp"
#include <algorithm>
#include <limits>

namespace lob {

FastOrderBook::FastOrderBook(size_t initialChunks)
    : orderMap_(131072) {
    bidChunks_.reserve(initialChunks + 16);
    askChunks_.reserve(initialChunks + 16);
    for (size_t c = 0; c < initialChunks; ++c) {
        auto bChunk = std::make_unique<FastPriceLevel[]>(CHUNK_SIZE);
        auto aChunk = std::make_unique<FastPriceLevel[]>(CHUNK_SIZE);
        for (size_t o = 0; o < CHUNK_SIZE; ++o) {
            Price p = static_cast<Price>(c * CHUNK_SIZE + o);
            bChunk[o].price = p;
            aChunk[o].price = p;
        }
        bidChunks_.push_back(std::move(bChunk));
        askChunks_.push_back(std::move(aChunk));
    }
}

FastPriceLevel* FastOrderBook::getBidLevel(Price price) {
    if (price < 0) return nullptr;
    size_t uPrice = static_cast<size_t>(price);
    size_t chunkIdx = uPrice / CHUNK_SIZE;
    size_t offset = uPrice % CHUNK_SIZE;

    if (chunkIdx >= bidChunks_.size()) {
        size_t oldSize = bidChunks_.size();
        bidChunks_.resize(chunkIdx + 1);
        for (size_t c = oldSize; c <= chunkIdx; ++c) {
            auto chunk = std::make_unique<FastPriceLevel[]>(CHUNK_SIZE);
            for (size_t o = 0; o < CHUNK_SIZE; ++o) {
                chunk[o].price = static_cast<Price>(c * CHUNK_SIZE + o);
            }
            bidChunks_[c] = std::move(chunk);
        }
    }
    return &bidChunks_[chunkIdx][offset];
}

FastPriceLevel* FastOrderBook::getAskLevel(Price price) {
    if (price < 0) return nullptr;
    size_t uPrice = static_cast<size_t>(price);
    size_t chunkIdx = uPrice / CHUNK_SIZE;
    size_t offset = uPrice % CHUNK_SIZE;

    if (chunkIdx >= askChunks_.size()) {
        size_t oldSize = askChunks_.size();
        askChunks_.resize(chunkIdx + 1);
        for (size_t c = oldSize; c <= chunkIdx; ++c) {
            auto chunk = std::make_unique<FastPriceLevel[]>(CHUNK_SIZE);
            for (size_t o = 0; o < CHUNK_SIZE; ++o) {
                chunk[o].price = static_cast<Price>(c * CHUNK_SIZE + o);
            }
            askChunks_[c] = std::move(chunk);
        }
    }
    return &askChunks_[chunkIdx][offset];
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
}

void FastOrderBook::insertActiveBidLevel(FastPriceLevel* level) {
    if (!bestBidLevel_) {
        level->prevActive = nullptr;
        level->nextActive = nullptr;
        bestBidLevel_ = level;
        return;
    }

    if (level->price > bestBidLevel_->price) {
        level->prevActive = nullptr;
        level->nextActive = bestBidLevel_;
        bestBidLevel_->prevActive = level;
        bestBidLevel_ = level;
        return;
    }

    FastPriceLevel* curr = bestBidLevel_;
    while (curr->nextActive && curr->nextActive->price > level->price) {
        curr = curr->nextActive;
    }

    level->nextActive = curr->nextActive;
    level->prevActive = curr;
    if (curr->nextActive) {
        curr->nextActive->prevActive = level;
    }
    curr->nextActive = level;
}

void FastOrderBook::insertActiveAskLevel(FastPriceLevel* level) {
    if (!bestAskLevel_) {
        level->prevActive = nullptr;
        level->nextActive = nullptr;
        bestAskLevel_ = level;
        return;
    }

    if (level->price < bestAskLevel_->price) {
        level->prevActive = nullptr;
        level->nextActive = bestAskLevel_;
        bestAskLevel_->prevActive = level;
        bestAskLevel_ = level;
        return;
    }

    FastPriceLevel* curr = bestAskLevel_;
    while (curr->nextActive && curr->nextActive->price < level->price) {
        curr = curr->nextActive;
    }

    level->nextActive = curr->nextActive;
    level->prevActive = curr;
    if (curr->nextActive) {
        curr->nextActive->prevActive = level;
    }
    curr->nextActive = level;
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
    if (price < 0) return 0;
    size_t uPrice = static_cast<size_t>(price);
    size_t chunkIdx = uPrice / CHUNK_SIZE;
    size_t offset = uPrice % CHUNK_SIZE;

    if (side == Side::BUY) {
        if (chunkIdx >= bidChunks_.size()) return 0;
        return bidChunks_[chunkIdx][offset].totalVolume;
    } else {
        if (chunkIdx >= askChunks_.size()) return 0;
        return askChunks_[chunkIdx][offset].totalVolume;
    }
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

    if (qty == 0 || (type == OrderType::LIMIT && price <= 0) || (type == OrderType::IOC && price <= 0)) {
        result.status = OrderStatus::REJECTED;
        return result;
    }

    if (orderMap_.find(id) != nullptr) {
        result.status = OrderStatus::REJECTED;
        return result;
    }

    Quantity remainingQty = qty;
    int64_t totalExecutedNotional = 0;

    if (side == Side::BUY) {
        matchAgainstAsks(result, id, price, remainingQty, type, ts);
    } else {
        matchAgainstBids(result, id, price, remainingQty, type, ts);
    }

    result.filledQuantity = qty - remainingQty;
    result.remainingQuantity = remainingQty;

    for (const auto& tr : result.trades) {
        totalExecutedNotional += static_cast<int64_t>(tr.price) * tr.quantity;
    }
    if (result.filledQuantity > 0) {
        result.executedAvgPrice = totalExecutedNotional / result.filledQuantity;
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
            FastPriceLevel* level = getBidLevel(price);
            bool wasEmpty = level->empty();
            level->append(order);
            totalBidVolume_ += remainingQty;
            if (wasEmpty) {
                insertActiveBidLevel(level);
            }
        } else {
            FastPriceLevel* level = getAskLevel(price);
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

void FastOrderBook::matchAgainstAsks(OrderResult& result, OrderId takerId, Price takerPrice, Quantity& remainingQty, OrderType type, Timestamp ts) {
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
            result.trades.push_back(trade);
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

void FastOrderBook::matchAgainstBids(OrderResult& result, OrderId takerId, Price takerPrice, Quantity& remainingQty, OrderType type, Timestamp ts) {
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
            result.trades.push_back(trade);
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
