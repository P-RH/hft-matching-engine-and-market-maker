#pragma once

#include "Common.hpp"
#include "Order.hpp"
#include <optional>
#include <vector>
#include <utility>

namespace lob {

class IOrderBook {
public:
    virtual ~IOrderBook() = default;

    virtual OrderResult addLimitOrder(OrderId id, Side side, Price price, Quantity qty, Timestamp ts = 0) = 0;
    virtual OrderResult addMarketOrder(OrderId id, Side side, Quantity qty, Timestamp ts = 0) = 0;
    virtual OrderResult addIOCOrder(OrderId id, Side side, Price price, Quantity qty, Timestamp ts = 0) = 0;
    virtual OrderResult cancelOrder(OrderId id, Timestamp ts = 0) = 0;

    [[nodiscard]] virtual bool hasOrder(OrderId id) const = 0;
    [[nodiscard]] virtual std::optional<Price> getBestBid() const = 0;
    [[nodiscard]] virtual std::optional<Price> getBestAsk() const = 0;
    [[nodiscard]] virtual Quantity getVolumeAtPrice(Side side, Price price) const = 0;
    [[nodiscard]] virtual Quantity getTotalBidVolume() const = 0;
    [[nodiscard]] virtual Quantity getTotalAskVolume() const = 0;
    [[nodiscard]] virtual size_t getOrderCount() const = 0;

    [[nodiscard]] virtual std::vector<std::pair<Price, Quantity>> getBidDepth(size_t maxLevels = 10) const = 0;
    [[nodiscard]] virtual std::vector<std::pair<Price, Quantity>> getAskDepth(size_t maxLevels = 10) const = 0;

    virtual void setTradeListener(TradeListener listener) = 0;
    virtual void clear() = 0;
};

} // namespace lob
