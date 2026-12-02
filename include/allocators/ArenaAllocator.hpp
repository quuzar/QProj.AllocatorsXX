#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <bit>
#include <utility>

namespace QProj::Allocator {
    class ArenaAllocator {
        std::unique_ptr<std::byte[]> memory_;
        uint64_t size_{};
        uint64_t offset_{};

    public:
        ArenaAllocator() {
            size_ = 0;
            offset_ = 0;
        }

        explicit ArenaAllocator(uint64_t size) {
            if (size == 0)
                throw "Size less than 1";

            memory_ = std::make_unique<std::byte[]>(size);
            size_  = size;
        }

        ArenaAllocator(const ArenaAllocator&) = delete;
        ArenaAllocator& operator=(const ArenaAllocator&) = delete;

        ArenaAllocator(ArenaAllocator&& alloc_) noexcept {
            memory_ = std::move(alloc_.memory_);
            size_ = alloc_.size_;
            offset_ = alloc_.offset_;

            alloc_.size_ = 0;
            alloc_.offset_ = 0;
        }

        ArenaAllocator& operator=(ArenaAllocator&& alloc_) noexcept {
            if (this == &alloc_)
                return *this;

            memory_ = std::move(alloc_.memory_);
            size_ = alloc_.size_;
            offset_ = alloc_.offset_;

            alloc_.size_ = 0;
            alloc_.offset_ = 0;

            return *this;
        }

        void* allocate(uint64_t size, uint64_t alignment) {
            if (!std::has_single_bit(alignment))
                throw "Invalid alignment";

            if (size == 0)
                throw "Size less than 1";

            if (size > size_ - offset_)
                throw "Container overflow";

            auto ptr_cur = reinterpret_cast<uintptr_t>(memory_.get() + offset_);

            auto padding = (alignment - ptr_cur % alignment) % alignment;

            if (padding > size_ - offset_ - size)
                throw "Container overflow";

            auto ptr = memory_.get() + offset_ + padding;

            offset_ += padding + size;

            return ptr;
        }

        void deallocate(void* ptr) {
            return;
        }

        template<typename T, typename... Args>
        T* construct(Args&&... args) {
            auto old_offset = offset_;
            auto ptr = allocate(sizeof(T), alignof(T));

            try {
                return std::construct_at(static_cast<T*>(ptr), std::forward<Args>(args)...);
            }
            catch (...) {
                offset_ = old_offset;
                throw;
            }
        }

        template<typename T>
        void destruct(T* ptr) {
            std::destroy_at(ptr);
        }

        uint64_t size() const noexcept {
            return offset_;
        }
        uint64_t capacity() const noexcept {
            return size_;
        }
        uint64_t remaining() const noexcept {
            return size_ - offset_;
        }

        void reset() {
            offset_ = 0;
        }

        ~ArenaAllocator() {
            reset();
        }
    };
}