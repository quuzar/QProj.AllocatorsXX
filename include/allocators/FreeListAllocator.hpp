#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <bit>
#include <utility>

namespace QProj::Allocator {
    class FreeListAllocator {
        struct Node {
            uint8_t size{};
            uint8_t index{};
        };

        static constexpr uint64_t block_size = 8;
        static constexpr uint64_t max_blocks = UINT8_MAX;
        static constexpr uint64_t max_allocation = max_blocks * block_size;

        std::unique_ptr<std::byte[]> memory_;
        std::unique_ptr<Node[]> metadata_;

        uint64_t size_{};
        uint64_t used_{};

        uint64_t find(uint64_t blocks, uint64_t alignment) const {
            if (alignment == 0 || alignment % block_size != 0)
                throw "Invalid alignment";

            if (blocks == 0 || blocks > size_ - used_)
                return UINT64_MAX;

            auto ptr_start = memory_.get();
            auto alg_start = reinterpret_cast<uintptr_t>(ptr_start);

            auto idx_start = ((alignment - alg_start % alignment) % alignment) / block_size;
            auto step = alignment / block_size;

            auto idx = idx_start;
            uint64_t count{};

            while (idx < size_) {
                const auto& node = metadata_[idx];

                if (node.size != 0) {
                    idx += node.size - node.index;

                    auto remainder = (idx - idx_start) % step;

                    if (remainder != 0)
                        idx += step - remainder;

                    count = 0;
                    continue;
                }

                ++count;
                ++idx;

                if (count == blocks)
                    return idx - count;
            }

            return UINT64_MAX;
        }

        uint64_t validate(void* ptr) const {
            auto cur_ptr = reinterpret_cast<uintptr_t>(ptr);
            auto mem_ptr = reinterpret_cast<uintptr_t>(memory_.get());

            if (cur_ptr < mem_ptr)
                return UINT64_MAX;

            auto diff_ptr = cur_ptr - mem_ptr;

            if (diff_ptr / block_size >= size_ || diff_ptr % block_size != 0)
                return UINT64_MAX;

            auto idx = diff_ptr / block_size;

            if (metadata_[idx].size == 0 || metadata_[idx].index != 0)
                return UINT64_MAX;

            return idx;
        }

        void* set_ptr(uint64_t idx_mem, uint64_t size_mem) {
            for (uint64_t i = 0; i < size_mem; ++i) {
                metadata_[idx_mem + i].size = static_cast<uint8_t>(size_mem);
                metadata_[idx_mem + i].index = static_cast<uint8_t>(i);
            }

            used_ += size_mem;

            return memory_.get() + idx_mem * block_size;
        }

    public:
        FreeListAllocator() = default;
        explicit FreeListAllocator(uint64_t size) {
            if (size < block_size)
                throw "Size less than block size";

            auto count_metadata = size / block_size;
            auto count_memory = count_metadata * 8;

            memory_ = std::make_unique<std::byte[]>(count_memory);
            metadata_ = std::make_unique<Node[]>(count_metadata);

            size_ = count_metadata;
            used_ = 0;
        }

        FreeListAllocator(const FreeListAllocator&) = delete;
        FreeListAllocator& operator=(const FreeListAllocator&) = delete;

        FreeListAllocator(FreeListAllocator&& alloc_) noexcept {
            memory_ = std::move(alloc_.memory_);
            metadata_ = std::move(alloc_.metadata_);
            size_ = alloc_.size_;
            used_ = alloc_.used_;

            alloc_.size_ = 0;
            alloc_.used_ = 0;
        }

        FreeListAllocator& operator=(FreeListAllocator&& alloc_) noexcept {
            if (this == &alloc_)
                return *this;

            memory_ = std::move(alloc_.memory_);
            metadata_ = std::move(alloc_.metadata_);
            size_ = alloc_.size_;
            used_ = alloc_.used_;

            alloc_.size_ = 0;
            alloc_.used_ = 0;

            return *this;
        }

        void* allocate(uint64_t size, uint64_t alignment) {
            if (size == 0 || size > max_allocation)
                throw "Invalid size";

            auto blocks = size / block_size + (size % block_size != 0);
            auto idx = find(blocks, alignment);

            if (idx == UINT64_MAX)
                throw "Container overflow";

            return set_ptr(idx, blocks);
        }

        void deallocate(void* ptr) {
            auto idx = validate(ptr);

            if (idx == UINT64_MAX)
                throw "Invalid pointer";

            auto blocks = metadata_[idx].size;

            for (uint64_t i = 0; i < blocks; ++i)
                metadata_[idx + i].size = 0;

            used_ -= blocks;
        }

        template<typename T, typename... Args>
        T* construct(Args&&... args) {
            auto alignment = alignof(T) < block_size ? block_size : alignof(T);
            auto ptr = static_cast<T*>(allocate(sizeof(T), alignment));

            try {
                return std::construct_at(ptr, std::forward<Args>(args)...);
            }
            catch (...) {
                deallocate(ptr);
                throw;
            }
        }

        template<typename T>
        void destruct(T* ptr) {
            if (validate(ptr) == UINT64_MAX)
                throw "Invalid pointer";

            std::destroy_at(ptr);
            deallocate(ptr);
        }

        uint64_t size() const noexcept {
            return used_ * block_size;
        }

        uint64_t capacity() const noexcept {
            return size_ * block_size;
        }

        uint64_t remaining() const noexcept {
            return (size_ - used_) * block_size;
        }

        void reset() noexcept {
            for (uint64_t i = 0; i < size_; ++i)
                metadata_[i].size = 0;

            used_ = 0;
        }

        ~FreeListAllocator() = default;
    };
}