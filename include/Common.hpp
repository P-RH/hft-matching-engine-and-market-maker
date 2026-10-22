#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <iostream>
#include <functional>
#include <vector>

namespace lob {

using Price = int64_t;
using Quantity = uint32_t;
using OrderId = uint64_t;
using Timestamp = uint64_t;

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

struct OrderResult {
    OrderStatus status{OrderStatus::REJECTED};
    OrderId orderId{0};
    Quantity originalQuantity{0};
    Quantity filledQuantity{0};
    Quantity remainingQuantity{0};
    Price executedAvgPrice{0};
    std::vector<Trade> trades;
};

// Callback signature for trade listener
using TradeListener = std::function<void(const Trade&)>;

} // namespace lob
