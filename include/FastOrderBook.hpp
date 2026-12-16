#pragma once

#include "IOrderBook.hpp"
#include "Order.hpp"
#include "MemoryPool.hpp"
#include "FlatHashMap.hpp"
#include "LevelBitmap.hpp"
#include <vector>
#include <memory>
#include <optional>

namespace lob {

struct FastPriceLevel {
    Price price{0};
    Quantity totalVolume{0};
    uint32_t orderCount{0};
    Order* head{nullptr};
    Order* tail{nullptr};

    // Intrusive doubly linked list of active price levels
    FastPriceLevel* prevActive{nullptr};
    FastPriceLevel* nextActive{nullptr};

    [[nodiscard]] bool empty() const noexcept {
        return head == nullptr;
    }

    void append(Order* order) noexcept {
        order->parentLevel = reinterpret_cast<PriceLevel*>(this);
        order->next = nullptr;
        order->prev = tail;
        if (tail) {
            tail->next = order;
        } else {
            head = order;
        }
        tail = order;
        totalVolume += order->quantity;
        ++orderCount;
    }

    void remove(Order* order) noexcept {
        if (order->prev) {
            order->prev->next = order->next;
        } else {
            head = order->next;
        }
        if (order->next) {
            order->next->prev = order->prev;
        } else {
            tail = order->prev;
        }
        order->prev = nullptr;
        order->next = nullptr;
        order->parentLevel = nullptr;
        totalVolume -= order->quantity;
        --orderCount;
    }
};

class FastOrderBook : public IOrderBook {
public:
    static constexpr size_t CHUNK_SIZE = 65536; // 64K levels per chunk
    // Widest band accepted: 2^28 ticks. The occupancy bitmaps cost one bit per
    // tick per side (32 MB each at this width, 128 KB for the default band).
    static constexpr Price MAX_BAND_WIDTH = Price{1} << 28;
    // Fill buffer capacity reserved at construction (see OrderResult::trades).
    static constexpr size_t INITIAL_FILL_CAPACITY = 1024;

    // The ladder covers exactly [band.minPrice, band.maxPrice]. Chunks are
    // allocated lazily the first time a price inside them is used, so memory
    // is bounded by the band width and only touched chunks cost anything.
    // Priced orders outside the band are rejected. Throws std::invalid_argument
    // if the band is invalid or wider than MAX_BAND_WIDTH.
    explicit FastOrderBook(PriceBand band = {});
    ~FastOrderBook() override = default;

    FastOrderBook(const FastOrderBook&) = delete;
    FastOrderBook& operator=(const FastOrderBook&) = delete;
    FastOrderBook(FastOrderBook&&) noexcept = default;
    FastOrderBook& operator=(FastOrderBook&&) noexcept = default;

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
    [[nodiscard]] size_t allocatedLadderChunks() const noexcept;

private:
    static FastPriceLevel* getLevel(std::vector<std::unique_ptr<FastPriceLevel[]>>& chunks, Price minPrice, Price price);
    static const FastPriceLevel* findLevel(const std::vector<std::unique_ptr<FastPriceLevel[]>>& chunks, Price minPrice, Price price) noexcept;

    [[nodiscard]] size_t ladderIndex(Price price) const noexcept {
        return static_cast<size_t>(price - priceBand_.minPrice);
    }
    FastPriceLevel* bidLevelAt(size_t idx) noexcept;
    FastPriceLevel* askLevelAt(size_t idx) noexcept;

    void insertActiveBidLevel(FastPriceLevel* level);
    void insertActiveAskLevel(FastPriceLevel* level);
    void removeActiveBidLevel(FastPriceLevel* level);
    void removeActiveAskLevel(FastPriceLevel* level);

    OrderResult processOrder(OrderId id, Side side, OrderType type, Price price, Quantity qty, Timestamp ts);
    void matchAgainstAsks(OrderId takerId, Price takerPrice, Quantity& remainingQty, int64_t& notional, OrderType type, Timestamp ts);
    void matchAgainstBids(OrderId takerId, Price takerPrice, Quantity& remainingQty, int64_t& notional, OrderType type, Timestamp ts);

    PriceBand priceBand_;

    // Segmented chunk ladder for pointer stability. Index = price - minPrice.
    // A null entry is a chunk that has not been touched yet.
    std::vector<std::unique_ptr<FastPriceLevel[]>> bidChunks_;
    std::vector<std::unique_ptr<FastPriceLevel[]>> askChunks_;

    // One bit per ladder index, set while that level has resting orders. Used
    // to find a new level's neighbours in O(log64 N) instead of walking the
    // active list (which made opening a deep level O(levels)).
    LevelBitmap bidOccupied_;
    LevelBitmap askOccupied_;

    // Heads of active sorted doubly linked list of price levels
    FastPriceLevel* bestBidLevel_{nullptr}; // Head of descending bid levels
    FastPriceLevel* bestAskLevel_{nullptr}; // Head of ascending ask levels

    // Memory pool for zero dynamic allocations during order creation
    MemoryPool<Order, 131072> orderPool_;

    // Fast open addressing hash map for O(1) order lookup
    FlatHashMap<Order*> orderMap_;

    TradeListener tradeListener_;

    // Reused for every call; OrderResult::trades points into it.
    std::vector<Trade> fills_;

    // Highest id accepted this session; new ids must be greater (see Common.hpp).
    OrderId lastAcceptedId_{INVALID_ORDER_ID};

    Quantity totalBidVolume_{0};
    Quantity totalAskVolume_{0};
};

} // namespace lob
