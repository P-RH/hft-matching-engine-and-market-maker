#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace lob {

// Hierarchical bitmap over [0, size): one bit per price level, set when the
// level has resting orders. Level 0 holds one bit per index; each word of a
// level is summarised by one bit in the level above, up to a single top word.
//
// With 64-bit words the height is ceil(log64(size)): 4 for the default
// 2^20-tick band. set/reset touch at most one word per level, and
// findNext/findPrev (nearest occupied index at or after / at or before i)
// climb until a word has a candidate and then descend with one
// count-trailing/leading-zeros per level. Every operation is therefore
// O(log64 N), independent of how many levels are occupied.
class LevelBitmap {
public:
    static constexpr size_t npos = static_cast<size_t>(-1);

    LevelBitmap() = default;
    explicit LevelBitmap(size_t size) { resize(size); }

    void resize(size_t size) {
        if (size == 0) throw std::invalid_argument("LevelBitmap size must be positive");
        size_ = size;
        levels_.clear();
        size_t bits = size;
        while (true) {
            const size_t words = (bits + 63) / 64;
            levels_.emplace_back(words, 0);
            if (words == 1) break;
            bits = words;
        }
    }

    [[nodiscard]] size_t size() const noexcept { return size_; }
    [[nodiscard]] size_t height() const noexcept { return levels_.size(); }
    [[nodiscard]] bool any() const noexcept { return levels_.back()[0] != 0; }

    [[nodiscard]] bool test(size_t i) const noexcept {
        return (levels_[0][i >> 6] >> (i & 63)) & 1u;
    }

    void set(size_t i) noexcept {
        for (auto& level : levels_) {
            uint64_t& word = level[i >> 6];
            const bool wasEmpty = (word == 0);
            word |= uint64_t{1} << (i & 63);
            if (!wasEmpty) return; // summary bits above are already set
            i >>= 6;
        }
    }

    void reset(size_t i) noexcept {
        for (auto& level : levels_) {
            uint64_t& word = level[i >> 6];
            word &= ~(uint64_t{1} << (i & 63));
            if (word != 0) return; // word still non-empty: summaries unchanged
            i >>= 6;
        }
    }

    // Smallest set index >= i, or npos.
    [[nodiscard]] size_t findNext(size_t i) const noexcept {
        if (i >= size_) return npos;
        size_t lvl = 0;
        size_t pos = i;
        while (true) {
            const size_t w = pos >> 6;
            const uint64_t word = levels_[lvl][w] & (~uint64_t{0} << (pos & 63));
            if (word) {
                pos = (w << 6) | static_cast<size_t>(std::countr_zero(word));
                break;
            }
            if (lvl + 1 == levels_.size()) return npos;
            pos = w + 1; // first candidate word to the right, as a bit one level up
            ++lvl;
            if ((pos >> 6) >= levels_[lvl].size()) return npos;
        }
        while (lvl > 0) {
            --lvl;
            pos = (pos << 6) | static_cast<size_t>(std::countr_zero(levels_[lvl][pos]));
        }
        return pos;
    }

    // Largest set index <= i, or npos. i may be >= size().
    [[nodiscard]] size_t findPrev(size_t i) const noexcept {
        if (i >= size_) i = size_ - 1;
        size_t lvl = 0;
        size_t pos = i;
        while (true) {
            const size_t w = pos >> 6;
            const unsigned b = static_cast<unsigned>(pos & 63);
            const uint64_t mask = (b == 63) ? ~uint64_t{0} : ((uint64_t{1} << (b + 1)) - 1);
            const uint64_t word = levels_[lvl][w] & mask;
            if (word) {
                pos = (w << 6) | static_cast<size_t>(63 - std::countl_zero(word));
                break;
            }
            if (w == 0 || lvl + 1 == levels_.size()) return npos;
            pos = w - 1; // first candidate word to the left, as a bit one level up
            ++lvl;
        }
        while (lvl > 0) {
            --lvl;
            pos = (pos << 6) | static_cast<size_t>(63 - std::countl_zero(levels_[lvl][pos]));
        }
        return pos;
    }

private:
    size_t size_{0};
    std::vector<std::vector<uint64_t>> levels_;
};

} // namespace lob
