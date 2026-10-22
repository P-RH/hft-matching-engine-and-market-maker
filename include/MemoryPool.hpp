#pragma once

#include <vector>
#include <memory>
#include <cstddef>
#include <cstdint>
#include <new>
#include <utility>
#include <stdexcept>

namespace lob {

template <typename T, size_t ChunkSize = 65536>
class MemoryPool {
private:
    union Node {
        T element;
        Node* nextFree;
        Node() {}
        ~Node() {}
    };

    struct Chunk {
        std::unique_ptr<Node[]> nodes;
        explicit Chunk(size_t size) : nodes(new Node[size]) {}
    };

    std::vector<Chunk> chunks_;
    Node* freeListHead_{nullptr};
    size_t allocatedCount_{0};
    size_t capacity_{0};

    void allocateChunk() {
        chunks_.emplace_back(ChunkSize);
        Node* chunkNodes = chunks_.back().nodes.get();
        for (size_t i = 0; i < ChunkSize - 1; ++i) {
            chunkNodes[i].nextFree = &chunkNodes[i + 1];
        }
        chunkNodes[ChunkSize - 1].nextFree = freeListHead_;
        freeListHead_ = &chunkNodes[0];
        capacity_ += ChunkSize;
    }

public:
    explicit MemoryPool(size_t initialChunks = 4) {
        chunks_.reserve(initialChunks + 16);
        for (size_t i = 0; i < initialChunks; ++i) {
            allocateChunk();
        }
    }

    ~MemoryPool() = default;

    MemoryPool(const MemoryPool&) = delete;
    MemoryPool& operator=(const MemoryPool&) = delete;
    MemoryPool(MemoryPool&&) noexcept = default;
    MemoryPool& operator=(MemoryPool&&) noexcept = default;

    template <typename... Args>
    [[nodiscard]] T* allocate(Args&&... args) {
        if (!freeListHead_) [[unlikely]] {
            allocateChunk();
        }
        Node* node = freeListHead_;
        freeListHead_ = freeListHead_->nextFree;
        ++allocatedCount_;
        T* ptr = ::new (static_cast<void*>(&node->element)) T(std::forward<Args>(args)...);
        return ptr;
    }

    void deallocate(T* ptr) noexcept {
        if (!ptr) return;
        ptr->~T();
        Node* node = reinterpret_cast<Node*>(ptr);
        node->nextFree = freeListHead_;
        freeListHead_ = node;
        --allocatedCount_;
    }

    void reset() {
        chunks_.clear();
        freeListHead_ = nullptr;
        allocatedCount_ = 0;
        capacity_ = 0;
        allocateChunk();
    }

    [[nodiscard]] size_t allocatedCount() const noexcept { return allocatedCount_; }
    [[nodiscard]] size_t capacity() const noexcept { return capacity_; }
};

} // namespace lob
