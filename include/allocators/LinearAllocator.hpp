#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <utility>

namespace QProj::Allocator {
    template<typename T>
    class LinearAllocator {
        std::unique_ptr<std::byte[]> memory_;
        uint64_t offset_{};
        uint64_t size_{};

    public:
        LinearAllocator() {
            size_ = 0;
            offset_ = 0;
        }

        explicit LinearAllocator(uint64_t size) {
            if (size == 0)
                throw "Size less than 1";

            if (size > SIZE_MAX / sizeof(T))
                throw "Size overflow";

            memory_ = std::make_unique<std::byte[]>(size * sizeof(T));
            size_  = size;
        }

        LinearAllocator(const LinearAllocator&) = delete;
        LinearAllocator(LinearAllocator&& alloc_) noexcept {
            memory_ = std::move(alloc_.memory_);
            size_ = alloc_.size_;
            offset_ = alloc_.offset_;

            alloc_.size_ = 0;
            alloc_.offset_ = 0;
        }

        LinearAllocator& operator=(const LinearAllocator&) = delete;
        LinearAllocator& operator=(LinearAllocator&& alloc_) noexcept {
            if (this == &alloc_)
                return *this;

            memory_ = std::move(alloc_.memory_);
            size_ = alloc_.size_;
            offset_ = alloc_.offset_;

            alloc_.size_ = 0;
            alloc_.offset_ = 0;

            return *this;
        }

        auto allocate() {
            const auto idx = offset_++;

            if (idx == size_) {
                --offset_;
                throw "Container overflow";
            }


            return std::launder(reinterpret_cast<T*>(memory_.get() + idx * sizeof(T)));
        }

        auto deallocate(T* ptr) const {
            // Ничего не происходит
            return;
        }

        template<typename... Args>
        T* construct(Args&&... args) {
            auto ptr = allocate();

            try {
                return std::construct_at(ptr, std::forward<Args>(args)...);
            }
            catch (...) {
                --offset_;
                throw;
            }
        }

        auto destruct(T* ptr) const {
            std::destroy_at(ptr);
        }

        auto size() const {
            return offset_;
        }

        auto capacity() const {
            return size_;
        }

        auto remaining() const {
            return size_ - offset_;
        }

        auto reset() {
            offset_ = 0;
        }

        ~LinearAllocator() {
            reset();
        }
    };
}