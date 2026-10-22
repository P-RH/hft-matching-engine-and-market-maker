#pragma once

#include "Common.hpp"

namespace lob {

struct PriceLevel; // Forward declaration

struct Order {
    OrderId id{0};
    Price price{0};
    Quantity quantity{0};
    Quantity initialQuantity{0};
    Side side{Side::BUY};
    OrderType type{OrderType::LIMIT};
    Timestamp timestamp{0};

    // Intrusive pointers for FIFO queue inside a PriceLevel
    Order* prev{nullptr};
    Order* next{nullptr};
    PriceLevel* parentLevel{nullptr};

    void reset() noexcept {
        id = 0;
        price = 0;
        quantity = 0;
        initialQuantity = 0;
        side = Side::BUY;
        type = OrderType::LIMIT;
        timestamp = 0;
        prev = nullptr;
        next = nullptr;
        parentLevel = nullptr;
    }
};

} // namespace lob
