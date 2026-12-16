#include "MapOrderBook.hpp"
#include <algorithm>
#include <limits>

namespace lob {

MapOrderBook::MapOrderBook(PriceBand band) : priceBand_(band) {
    priceBand_.validate();
    fills_.reserve(1024);
}

void MapOrderBook::clear() {
    bids_.clear();
    asks_.clear();
    orderMap_.clear();
    totalBidVolume_ = 0;
    totalAskVolume_ = 0;
    fills_.clear();
    lastAcceptedId_ = INVALID_ORDER_ID;
}

bool MapOrderBook::hasOrder(OrderId id) const {
    return orderMap_.find(id) != orderMap_.end();
}

std::optional<Price> MapOrderBook::getBestBid() const {
    if (bids_.empty()) return std::nullopt;
    return bids_.begin()->first;
}

std::optional<Price> MapOrderBook::getBestAsk() const {
    if (asks_.empty()) return std::nullopt;
    return asks_.begin()->first;
}

Quantity MapOrderBook::getVolumeAtPrice(Side side, Price price) const {
    if (side == Side::BUY) {
        auto it = bids_.find(price);
        return (it != bids_.end()) ? it->second.totalVolume : 0;
    } else {
        auto it = asks_.find(price);
        return (it != asks_.end()) ? it->second.totalVolume : 0;
    }
}

Quantity MapOrderBook::getTotalBidVolume() const {
    return totalBidVolume_;
}

Quantity MapOrderBook::getTotalAskVolume() const {
    return totalAskVolume_;
}

size_t MapOrderBook::getOrderCount() const {
    return orderMap_.size();
}

std::vector<std::pair<Price, Quantity>> MapOrderBook::getBidDepth(size_t maxLevels) const {
    std::vector<std::pair<Price, Quantity>> depth;
    depth.reserve(maxLevels);
    for (const auto& [price, level] : bids_) {
        if (depth.size() >= maxLevels) break;
        depth.emplace_back(price, level.totalVolume);
    }
    return depth;
}

std::vector<std::pair<Price, Quantity>> MapOrderBook::getAskDepth(size_t maxLevels) const {
    std::vector<std::pair<Price, Quantity>> depth;
    depth.reserve(maxLevels);
    for (const auto& [price, level] : asks_) {
        if (depth.size() >= maxLevels) break;
        depth.emplace_back(price, level.totalVolume);
    }
    return depth;
}

OrderResult MapOrderBook::addLimitOrder(OrderId id, Side side, Price price, Quantity qty, Timestamp ts) {
    return processOrder(id, side, OrderType::LIMIT, price, qty, ts);
}

OrderResult MapOrderBook::addMarketOrder(OrderId id, Side side, Quantity qty, Timestamp ts) {
    Price dummyPrice = (side == Side::BUY) ? std::numeric_limits<Price>::max() : 0;
    return processOrder(id, side, OrderType::MARKET, dummyPrice, qty, ts);
}

OrderResult MapOrderBook::addIOCOrder(OrderId id, Side side, Price price, Quantity qty, Timestamp ts) {
    return processOrder(id, side, OrderType::IOC, price, qty, ts);
}

OrderResult MapOrderBook::processOrder(OrderId id, Side side, OrderType type, Price price, Quantity qty, Timestamp ts) {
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

    // Ids must increase (see Common.hpp); this also catches duplicates of resting orders.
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
        if (type == OrderType::LIMIT) {
            result.status = OrderStatus::PARTIALLY_FILLED;
        } else {
            // Market / IOC remainder is cancelled
            result.status = OrderStatus::PARTIALLY_FILLED;
        }
    } else {
        if (type == OrderType::LIMIT) {
            result.status = OrderStatus::NEW;
        } else {
            // Market or IOC with zero fill cancelled
            result.status = OrderStatus::CANCELLED;
        }
    }

    // If LIMIT order has remaining quantity, insert into book
    if (type == OrderType::LIMIT && remainingQty > 0) {
        if (side == Side::BUY) {
            auto& level = bids_[price];
            level.price = price;
            level.totalVolume += remainingQty;
            totalBidVolume_ += remainingQty;

            Order order;
            order.id = id;
            order.price = price;
            order.quantity = remainingQty;
            order.initialQuantity = qty;
            order.side = side;
            order.type = type;
            order.timestamp = ts;

            level.orders.push_back(order);
            auto it = std::prev(level.orders.end());
            orderMap_[id] = OrderLocation{side, price, it};
        } else {
            auto& level = asks_[price];
            level.price = price;
            level.totalVolume += remainingQty;
            totalAskVolume_ += remainingQty;

            Order order;
            order.id = id;
            order.price = price;
            order.quantity = remainingQty;
            order.initialQuantity = qty;
            order.side = side;
            order.type = type;
            order.timestamp = ts;

            level.orders.push_back(order);
            auto it = std::prev(level.orders.end());
            orderMap_[id] = OrderLocation{side, price, it};
        }
    }

    return result;
}

void MapOrderBook::matchAgainstAsks(OrderId takerId, Price takerPrice, Quantity& remainingQty, int64_t& notional, OrderType type, Timestamp ts) {
    while (remainingQty > 0 && !asks_.empty()) {
        auto bestAskIt = asks_.begin();
        Price bestAskPrice = bestAskIt->first;

        if (type != OrderType::MARKET && bestAskPrice > takerPrice) {
            break; // No more price overlap
        }

        auto& level = bestAskIt->second;
        auto orderIt = level.orders.begin();

        while (remainingQty > 0 && orderIt != level.orders.end()) {
            Order& makerOrder = *orderIt;
            Quantity matchQty = std::min(remainingQty, makerOrder.quantity);

            Trade trade{
                .makerOrderId = makerOrder.id,
                .takerOrderId = takerId,
                .price = makerOrder.price,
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
            makerOrder.quantity -= matchQty;
            level.totalVolume -= matchQty;
            totalAskVolume_ -= matchQty;

            if (makerOrder.quantity == 0) {
                orderMap_.erase(makerOrder.id);
                orderIt = level.orders.erase(orderIt);
            } else {
                // Maker still has remaining quantity, taker is fulfilled
                break;
            }
        }

        if (level.empty()) {
            asks_.erase(bestAskIt);
        }
    }
}

void MapOrderBook::matchAgainstBids(OrderId takerId, Price takerPrice, Quantity& remainingQty, int64_t& notional, OrderType type, Timestamp ts) {
    while (remainingQty > 0 && !bids_.empty()) {
        auto bestBidIt = bids_.begin();
        Price bestBidPrice = bestBidIt->first;

        if (type != OrderType::MARKET && bestBidPrice < takerPrice) {
            break; // No more price overlap
        }

        auto& level = bestBidIt->second;
        auto orderIt = level.orders.begin();

        while (remainingQty > 0 && orderIt != level.orders.end()) {
            Order& makerOrder = *orderIt;
            Quantity matchQty = std::min(remainingQty, makerOrder.quantity);

            Trade trade{
                .makerOrderId = makerOrder.id,
                .takerOrderId = takerId,
                .price = makerOrder.price,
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
            makerOrder.quantity -= matchQty;
            level.totalVolume -= matchQty;
            totalBidVolume_ -= matchQty;

            if (makerOrder.quantity == 0) {
                orderMap_.erase(makerOrder.id);
                orderIt = level.orders.erase(orderIt);
            } else {
                // Maker still has remaining quantity, taker is fulfilled
                break;
            }
        }

        if (level.empty()) {
            bids_.erase(bestBidIt);
        }
    }
}

OrderResult MapOrderBook::cancelOrder(OrderId id, [[maybe_unused]] Timestamp ts) {
    OrderResult result;
    result.orderId = id;

    auto it = orderMap_.find(id);
    if (it == orderMap_.end()) {
        result.status = OrderStatus::REJECTED;
        return result;
    }

    const OrderLocation& loc = it->second;
    if (loc.side == Side::BUY) {
        auto levelIt = bids_.find(loc.price);
        if (levelIt != bids_.end()) {
            auto& level = levelIt->second;
            Quantity cancelledQty = loc.listIter->quantity;
            level.totalVolume -= cancelledQty;
            totalBidVolume_ -= cancelledQty;

            level.orders.erase(loc.listIter);
            if (level.empty()) {
                bids_.erase(levelIt);
            }
            result.filledQuantity = 0;
            result.remainingQuantity = cancelledQty;
            result.status = OrderStatus::CANCELLED;
        }
    } else {
        auto levelIt = asks_.find(loc.price);
        if (levelIt != asks_.end()) {
            auto& level = levelIt->second;
            Quantity cancelledQty = loc.listIter->quantity;
            level.totalVolume -= cancelledQty;
            totalAskVolume_ -= cancelledQty;

            level.orders.erase(loc.listIter);
            if (level.empty()) {
                asks_.erase(levelIt);
            }
            result.filledQuantity = 0;
            result.remainingQuantity = cancelledQty;
            result.status = OrderStatus::CANCELLED;
        }
    }

    orderMap_.erase(it);
    return result;
}

} // namespace lob
