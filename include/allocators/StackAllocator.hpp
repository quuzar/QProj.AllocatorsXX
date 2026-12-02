#pragma once

#include <cstdint>
#include <new>
#include <memory>
#include <utility>
#include <cstddef>

namespace QProj::Allocator {
    template<typename T>
    class StackAllocator {
        std::unique_ptr<std::byte[]> memory_;
        uint64_t size_{};
        uint64_t offset_{};

    public:
        StackAllocator() {
            size_ = 0;
            offset_ = 0;
        }

        explicit StackAllocator(uint64_t size) {
            if (size == 0)
                throw "Size less than 1";

            if (size > SIZE_MAX / sizeof(T))
                throw "Size overflow";

            memory_ = std::make_unique<std::byte[]>(size * sizeof(T));
            size_  = size;
        }

        StackAllocator(const StackAllocator&) = delete;
        StackAllocator& operator=(const StackAllocator&) = delete;

        StackAllocator(StackAllocator&& alloc_)  noexcept {
            memory_ = std::move(alloc_.memory_);
            size_ = alloc_.size_;
            offset_ = alloc_.offset_;

            alloc_.size_ = 0;
            alloc_.offset_ = 0;
        }
        StackAllocator& operator=(StackAllocator&& alloc_) noexcept {
            if (this == &alloc_)
                return *this;

            reset();
            memory_ = std::move(alloc_.memory_);
            size_ = alloc_.size_;
            offset_ = alloc_.offset_;

            alloc_.size_ = 0;
            alloc_.offset_ = 0;

            return *this;
        }

        auto allocate() {
            if (offset_ >= size_)
                throw "Container overflow";

            auto idx = offset_++;

            return reinterpret_cast<T*>(memory_.get() + idx * sizeof(T));
        }

        auto deallocate() {
            if (offset_ == 0)
                throw "Empty container";
            offset_--;
        }

        template<typename... Args>
        auto construct(Args&&... args) {
            auto ptr = allocate();

            try {
                return std::construct_at(ptr, std::forward<Args>(args)...);
            } catch (...) {
                offset_--;
                throw;
            }
        }

        auto destruct(T* ptr) {
            if (offset_ == 0)
                throw "Empty container";

            if (ptr != reinterpret_cast<T*>(memory_.get() + (offset_ - 1) * sizeof(T)))
                throw "Invalid pointer";

            std::destroy_at(ptr);
            deallocate();
        }

        auto size() const noexcept {
            return offset_;
        }

        auto capacity() const noexcept {
            return size_;
        }

        auto remaining() const noexcept {
            return size_ - offset_;
        }

        auto reset() {
            offset_ = 0;
        }

        ~StackAllocator() {
            reset();
        }
    };
}