#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <bit>
#include <span>
#include <utility>

namespace QProj::Allocator {
    template<typename T>
    class SlabAllocator {
        static constexpr uint64_t slab_size = 64;

        struct Node {
            alignas(T) std::byte memory[sizeof(T) * slab_size];
        };

        struct MetaBlock {
            uint64_t bitmap{};
        };

        std::unique_ptr<Node[]> memory_;
        std::unique_ptr<MetaBlock[]> metadata_;

        uint64_t size_{};
        uint64_t used_{};

        uint64_t validate(T* ptr) const {
            auto cur_ptr = reinterpret_cast<uintptr_t>(ptr);
            auto mem_ptr = reinterpret_cast<uintptr_t>(memory_.get());

            if (cur_ptr < mem_ptr)
                throw "Invalid pointer";

            auto diff = cur_ptr - mem_ptr;

            auto idx = diff / sizeof(Node);
            auto offset = diff % sizeof(Node);

            if (idx >= size_)
                throw "Invalid pointer";

            if (offset % sizeof(T) != 0)
                throw "Invalid pointer";

            auto idx_bit = offset / sizeof(T);

            if (idx_bit >= slab_size)
                throw "Invalid pointer";

            if ((metadata_[idx].bitmap & (uint64_t{1} << idx_bit)) == 0)
                throw "Invalid pointer";

            return idx * slab_size + idx_bit;
        }

    public:
        SlabAllocator() = default;

        explicit SlabAllocator(uint64_t size) {
            if (size == 0)
                throw "Size less than 1";

            if (size > SIZE_MAX / sizeof(Node))
                throw "Size overflow";

            memory_ = std::make_unique<Node[]>(size);
            metadata_ = std::make_unique<MetaBlock[]>(size);

            size_ = size;
            used_ = 0;
        }

        SlabAllocator(const SlabAllocator&) = delete;
        SlabAllocator& operator= (const SlabAllocator&) = delete;

        SlabAllocator(SlabAllocator&& alloc_) noexcept {
            memory_ = std::move(alloc_.memory_);
            metadata_ = std::move(alloc_.metadata_);

            size_ = alloc_.size_;
            used_ = alloc_.used_;

            alloc_.size_ = 0;
            alloc_.used_ = 0;
        }

        SlabAllocator& operator= (SlabAllocator&& alloc_) noexcept {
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

        T* allocate() {
            if (size_ == 0)
                throw "Free container";

            if (used_ == size_ * slab_size)
                throw "Container overflow";

            uint64_t idx{0};
            uint64_t idx_free{UINT64_MAX};

            MetaBlock* meta_node{nullptr};

            while (idx != size_) {
                auto bitmap = metadata_[idx].bitmap;

                if (bitmap == UINT64_MAX) {
                    ++idx;
                    continue;
                }

                if (bitmap != 0) {
                    meta_node = metadata_.get() + idx;
                    break;
                }

                idx_free = idx;
                ++idx;
            }

            if (meta_node == nullptr) {
                if (idx_free == UINT64_MAX)
                    throw "Container overflow";

                meta_node = metadata_.get() + idx_free;
                idx = idx_free;
            }

            auto idx_set = std::countr_zero(~meta_node->bitmap);
            meta_node->bitmap |= uint64_t{1} << idx_set;

            ++used_;

            return reinterpret_cast<T*>(memory_[idx].memory + idx_set * sizeof(T));
        }

        void deallocate(T* ptr) {
            auto idx = validate(ptr);

            auto idx_slab = idx / slab_size;
            auto idx_bit = idx % slab_size;

            metadata_[idx_slab].bitmap &= ~(uint64_t{1} << idx_bit);

            --used_;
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
            std::destroy_at(ptr);
            deallocate(ptr);
        }

        uint64_t size() const noexcept {
            return used_;
        }

        uint64_t capacity() const noexcept {
            return size_ * slab_size;
        }

        uint64_t remaining() const noexcept {
            return size_ * slab_size - used_;
        }

        void reset() noexcept {
            for (uint64_t i = 0; i < size_; ++i)
                metadata_[i].bitmap = 0;

            used_ = 0;
        }

        ~SlabAllocator() = default;
    };
}