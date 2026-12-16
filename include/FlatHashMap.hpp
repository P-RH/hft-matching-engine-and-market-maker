#pragma once

#include <cstdint>
#include <vector>
#include <limits>
#include <cstring>
#include <utility>
#include <stdexcept>
#include <cassert>

namespace lob {

// High-performance flat open-addressing hash map with linear probing
// Designed specifically for OrderId (uint64_t) -> Value
template <typename Value, OrderId EmptyKey = 0>
class FlatHashMap {
public:
    struct Entry {
        OrderId key{EmptyKey};
        Value value{};
    };

    explicit FlatHashMap(size_t initialCapacity = 65536) {
        size_t cap = 16;
        while (cap < initialCapacity) {
            cap <<= 1;
        }
        capacity_ = cap;
        mask_ = capacity_ - 1;
        entries_.resize(capacity_);
    }

    void clear() noexcept {
        for (auto& e : entries_) {
            e.key = EmptyKey;
        }
        size_ = 0;
    }

    [[nodiscard]] size_t size() const noexcept { return size_; }
    [[nodiscard]] size_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }

    [[nodiscard]] static constexpr uint64_t hashKey(OrderId k) noexcept {
        // Fast 64-bit mixer (SplitMix64)
        k ^= k >> 30;
        k *= 0xbf58476d1ce4e5b9ULL;
        k ^= k >> 27;
        k *= 0x94d049bb133111ebULL;
        k ^= k >> 31;
        return k;
    }

    // EmptyKey marks free slots, so it can never be stored. Callers must
    // reject it before inserting (the order books do, at the API boundary).
    void insert(OrderId key, Value val) {
        assert(key != EmptyKey && "EmptyKey is reserved and cannot be inserted");
        if (size_ * 10 >= capacity_ * 7) { // 70% load factor
            grow();
        }

        size_t idx = hashKey(key) & mask_;
        while (entries_[idx].key != EmptyKey && entries_[idx].key != key) {
            idx = (idx + 1) & mask_;
        }

        if (entries_[idx].key == EmptyKey) {
            ++size_;
        }
        entries_[idx].key = key;
        entries_[idx].value = val;
    }

    [[nodiscard]] Value* find(OrderId key) noexcept {
        size_t idx = hashKey(key) & mask_;
        while (entries_[idx].key != EmptyKey) {
            if (entries_[idx].key == key) {
                return &entries_[idx].value;
            }
            idx = (idx + 1) & mask_;
        }
        return nullptr;
    }

    [[nodiscard]] const Value* find(OrderId key) const noexcept {
        size_t idx = hashKey(key) & mask_;
        while (entries_[idx].key != EmptyKey) {
            if (entries_[idx].key == key) {
                return &entries_[idx].value;
            }
            idx = (idx + 1) & mask_;
        }
        return nullptr;
    }

    bool erase(OrderId key) noexcept {
        size_t idx = hashKey(key) & mask_;
        while (entries_[idx].key != EmptyKey) {
            if (entries_[idx].key == key) {
                // Backward-shift deletion to preserve cluster without tombstones
                shiftDelete(idx);
                --size_;
                return true;
            }
            idx = (idx + 1) & mask_;
        }
        return false;
    }

private:
    void shiftDelete(size_t slotToRemove) noexcept {
        size_t i = slotToRemove;
        size_t j = i;
        while (true) {
            entries_[i].key = EmptyKey;
            entries_[i].value = Value{};

            while (true) {
                j = (j + 1) & mask_;
                if (entries_[j].key == EmptyKey) {
                    return; // Reached end of cluster
                }
                size_t natural = hashKey(entries_[j].key) & mask_;
                // Check if entry j was displaced past i
                if ((i <= j) ? (natural <= i || natural > j) : (natural <= i && natural > j)) {
                    break;
                }
            }
            entries_[i] = entries_[j];
            i = j;
        }
    }

    void grow() {
        size_t newCap = capacity_ * 2;
        std::vector<Entry> oldEntries = std::move(entries_);
        entries_.resize(newCap);
        for (auto& e : entries_) {
            e.key = EmptyKey;
        }
        capacity_ = newCap;
        mask_ = newCap - 1;
        size_ = 0;

        for (const auto& e : oldEntries) {
            if (e.key != EmptyKey) {
                insert(e.key, e.value);
            }
        }
    }

    std::vector<Entry> entries_;
    size_t capacity_{0};
    size_t mask_{0};
    size_t size_{0};
};

} // namespace lob
