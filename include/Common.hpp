#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <iostream>
#include <functional>
#include <vector>
#include <span>
#include <stdexcept>

namespace lob {

using Price = int64_t;
using Quantity = uint32_t;
using OrderId = uint64_t;
using Timestamp = uint64_t;

// Order id 0 is reserved as the "no order" sentinel (FlatHashMap uses it to
// mark empty slots). Both books reject it at the API boundary.
//
// Order ids must also be strictly increasing within a book session (from
// construction or the last clear()). Any new order whose id is not greater
// than the last accepted id is REJECTED, so an id can never be reused, even
// after its order has filled or been cancelled. This is how exchange-assigned
// order reference numbers work (e.g. NASDAQ ITCH); a gateway that receives
// arbitrary client order ids would map them to such sequence numbers. It
// costs one comparison and no memory, unlike remembering every id ever seen.
inline constexpr OrderId INVALID_ORDER_ID = 0;

// Inclusive range of prices (in ticks) that a book accepts for orders that
// carry a price (LIMIT and IOC). Anything outside the band is REJECTED, the
// way an exchange rejects orders outside its price collars. FastOrderBook
// uses the band to size its price ladder, so memory is bounded by the band
// width rather than by the largest price a client happens to send.
struct PriceBand {
    Price minPrice{1};
    Price maxPrice{(Price{1} << 20) - 1}; // 1,048,575 ticks ($10,485.75 at 1c ticks)

    [[nodiscard]] constexpr bool contains(Price p) const noexcept {
        return p >= minPrice && p <= maxPrice;
    }

    // Throws std::invalid_argument unless 1 <= minPrice <= maxPrice.
    constexpr void validate() const {
        if (minPrice < 1 || maxPrice < minPrice) {
            throw std::invalid_argument("PriceBand requires 1 <= minPrice <= maxPrice");
        }
    }
};

enum class Side : uint8_t {
    BUY = 0,
    SELL = 1
};

[[nodiscard]] constexpr Side oppositeSide(Side side) noexcept {
    return side == Side::BUY ? Side::SELL : Side::BUY;
}

[[nodiscard]] constexpr const char* sideToString(Side side) noexcept {
    return side == Side::BUY ? "BUY" : "SELL";
}

enum class OrderType : uint8_t {
    LIMIT = 0,
    MARKET = 1,
    IOC = 2,
    CANCEL = 3
};

[[nodiscard]] constexpr const char* orderTypeToString(OrderType type) noexcept {
    switch (type) {
        case OrderType::LIMIT: return "LIMIT";
        case OrderType::MARKET: return "MARKET";
        case OrderType::IOC: return "IOC";
        case OrderType::CANCEL: return "CANCEL";
        default: return "UNKNOWN";
    }
}

enum class OrderStatus : uint8_t {
    NEW = 0,
    PARTIALLY_FILLED = 1,
    FILLED = 2,
    CANCELLED = 3,
    REJECTED = 4
};

[[nodiscard]] constexpr const char* orderStatusToString(OrderStatus status) noexcept {
    switch (status) {
        case OrderStatus::NEW: return "NEW";
        case OrderStatus::PARTIALLY_FILLED: return "PARTIALLY_FILLED";
        case OrderStatus::FILLED: return "FILLED";
        case OrderStatus::CANCELLED: return "CANCELLED";
        case OrderStatus::REJECTED: return "REJECTED";
        default: return "UNKNOWN";
    }
}

inline std::ostream& operator<<(std::ostream& os, OrderStatus status) {
    return os << orderStatusToString(status);
}

inline std::ostream& operator<<(std::ostream& os, Side side) {
    return os << sideToString(side);
}

inline std::ostream& operator<<(std::ostream& os, OrderType type) {
    return os << orderTypeToString(type);
}

struct Trade {
    OrderId makerOrderId{0};
    OrderId takerOrderId{0};
    Price price{0};
    Quantity quantity{0};
    Timestamp timestamp{0};
    Side takerSide{Side::BUY};
};

// Execution report for one call into a book.
//
// `trades` is a view into a fill buffer owned by the book, so reporting fills
// does not allocate. The view is valid until the next call that modifies the
// same book (add*, cancelOrder, clear); copy the trades out first if you need
// them longer. The buffer is reserved up front and only grows when a single
// order fills against more resting orders than any order before it.
struct OrderResult {
    OrderStatus status{OrderStatus::REJECTED};
    OrderId orderId{0};
    Quantity originalQuantity{0};
    Quantity filledQuantity{0};
    Quantity remainingQuantity{0};
    int64_t executedNotional{0};   // sum of price * quantity over all fills, exact
    double executedAvgPrice{0.0};  // executedNotional / filledQuantity, 0 if nothing filled
    std::span<const Trade> trades;
};

// Callback signature for trade listener
using TradeListener = std::function<void(const Trade&)>;

} // namespace lob
