#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <utility>

namespace QProj::Allocator {
    template<typename T>
    class PoolAllocator {

        struct Node {
            alignas(T) std::byte mem[sizeof(T)]{};
            uint64_t next_free{};
        };

        std::unique_ptr<Node[]> memory_;
        uint64_t size_{};
        uint64_t count_{};
        uint64_t head_{UINT64_MAX};

        uint64_t validate(T* ptr) const {
            if (count_ == 0)
                throw "Empty container";

            auto cur_ptr = reinterpret_cast<uintptr_t>(ptr);
            auto cur_mem = reinterpret_cast<uintptr_t>(memory_.get());

            if (cur_ptr < cur_mem)
                throw "Invalid pointer";

            auto diff = cur_ptr - cur_mem;

            if (diff % sizeof(Node) != 0)
                throw "Invalid pointer";

            auto idx = diff / sizeof(Node);

            if (idx >= size_)
                throw "Invalid pointer";

            if (memory_[idx].next_free != UINT64_MAX - 1)
                throw "Invalid pointer";

            return idx;
        }

    public:
        PoolAllocator() = default;

        explicit PoolAllocator(uint64_t size) {
            if (size == 0)
                throw "Size less than 1";

            if (size > SIZE_MAX / sizeof(Node))
                throw "Size overflow";

            memory_ = std::make_unique<Node[]>(size);
            size_ = size;

            reset();
        }

        PoolAllocator(const PoolAllocator&) = delete;
        PoolAllocator& operator=(const PoolAllocator&) = delete;

        PoolAllocator(PoolAllocator&& alloc_) noexcept {
            memory_ = std::move(alloc_.memory_);
            size_ = alloc_.size_;
            count_ = alloc_.count_;
            head_ = alloc_.head_;

            alloc_.size_ = 0;
            alloc_.count_ = 0;
            alloc_.head_ = UINT64_MAX;
        }

        PoolAllocator& operator=(PoolAllocator&& alloc_) noexcept {
            if (this == &alloc_)
                return *this;

            memory_ = std::move(alloc_.memory_);
            size_ = alloc_.size_;
            count_ = alloc_.count_;
            head_ = alloc_.head_;

            alloc_.size_ = 0;
            alloc_.count_ = 0;
            alloc_.head_ = UINT64_MAX;

            return *this;
        }

        T* allocate() {
            if (size_ == 0 || count_ == size_ || head_ == UINT64_MAX)
                throw "Container overflow";

            auto& node = memory_[head_];
            head_ = node.next_free;
            node.next_free = UINT64_MAX - 1;

            ++count_;

            return reinterpret_cast<T*>(node.mem);
        }

        void deallocate(T* ptr) {
            auto idx = validate(ptr);

            memory_[idx].next_free = head_;
            head_ = idx;

            --count_;
        }


        template<typename... Args>
        T* construct(Args&&... args) {
            auto ptr = allocate();

            try {
                return std::construct_at(ptr, std::forward<Args>(args)...);
            } catch (...) {
                deallocate(ptr);
                throw;
            }
        }

        void destruct(T* ptr) {
            auto idx = validate(ptr);

            std::destroy_at(ptr);

            memory_[idx].next_free = head_;
            head_ = idx;

            --count_;
        }

        uint64_t size() const noexcept {
            return count_;
        }
        uint64_t capacity() const noexcept {
            return size_;
        }
        uint64_t remaining() const noexcept {
            return size_ - count_;
        }

        void reset() noexcept {
            count_ = 0;
            head_ = size_ == 0 ? UINT64_MAX : 0;

            for (uint64_t i = 0; i < size_; ++i)
                memory_[i].next_free = i + 1;

            if (size_ != 0)
                memory_[size_ - 1].next_free = UINT64_MAX;
        }

        ~PoolAllocator() = default;
    };
}