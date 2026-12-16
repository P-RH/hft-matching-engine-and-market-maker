#pragma once

#include "IOrderBook.hpp"
#include <map>
#include <list>
#include <unordered_map>
#include <memory>

namespace lob {

class MapOrderBook : public IOrderBook {
public:
    struct MapPriceLevel {
        Price price{0};
        Quantity totalVolume{0};
        std::list<Order> orders;

        [[nodiscard]] bool empty() const noexcept {
            return orders.empty();
        }
    };

    struct OrderLocation {
        Side side;
        Price price;
        std::list<Order>::iterator listIter;
    };

    explicit MapOrderBook(PriceBand band = {});
    ~MapOrderBook() override = default;

    OrderResult addLimitOrder(OrderId id, Side side, Price price, Quantity qty, Timestamp ts = 0) override;
    OrderResult addMarketOrder(OrderId id, Side side, Quantity qty, Timestamp ts = 0) override;
    OrderResult addIOCOrder(OrderId id, Side side, Price price, Quantity qty, Timestamp ts = 0) override;
    OrderResult cancelOrder(OrderId id, Timestamp ts = 0) override;

    [[nodiscard]] bool hasOrder(OrderId id) const override;
    [[nodiscard]] std::optional<Price> getBestBid() const override;
    [[nodiscard]] std::optional<Price> getBestAsk() const override;
    [[nodiscard]] Quantity getVolumeAtPrice(Side side, Price price) const override;
    [[nodiscard]] Quantity getTotalBidVolume() const override;
    [[nodiscard]] Quantity getTotalAskVolume() const override;
    [[nodiscard]] size_t getOrderCount() const override;

    [[nodiscard]] std::vector<std::pair<Price, Quantity>> getBidDepth(size_t maxLevels = 10) const override;
    [[nodiscard]] std::vector<std::pair<Price, Quantity>> getAskDepth(size_t maxLevels = 10) const override;

    void setTradeListener(TradeListener listener) override {
        tradeListener_ = std::move(listener);
    }

    void clear() override;

    [[nodiscard]] const PriceBand& priceBand() const noexcept { return priceBand_; }

private:
    std::map<Price, MapPriceLevel, std::greater<Price>> bids_;
    std::map<Price, MapPriceLevel, std::less<Price>> asks_;
    std::unordered_map<OrderId, OrderLocation> orderMap_;
    TradeListener tradeListener_;
    PriceBand priceBand_;

    Quantity totalBidVolume_{0};
    Quantity totalAskVolume_{0};

    OrderResult processOrder(OrderId id, Side side, OrderType type, Price price, Quantity qty, Timestamp ts);
    void matchAgainstBids(OrderResult& result, OrderId takerId, Price takerPrice, Quantity& remainingQty, OrderType type, Timestamp ts);
    void matchAgainstAsks(OrderResult& result, OrderId takerId, Price takerPrice, Quantity& remainingQty, OrderType type, Timestamp ts);
};

} // namespace lob
