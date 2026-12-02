#include <catch2/catch_test_macros.hpp>
#include <allocators/FreeListAllocator.hpp>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

using QProj::Allocator::FreeListAllocator;

namespace {
    constexpr uint64_t block_size = 8;
    constexpr uint64_t max_request = 2040;
    constexpr uint64_t missing = UINT64_MAX;

    uint64_t rounded(uint64_t bytes) {
        return ((bytes + 7) / 8) * 8;
    }

    void check_state(const FreeListAllocator& allocator, uint64_t used, uint64_t capacity) {
        REQUIRE(allocator.size() == used);
        REQUIRE(allocator.capacity() == capacity);
        REQUIRE(allocator.remaining() == capacity - used);
    }

    template<typename F>
    void check_error(F&& fn, std::string_view expected) {
        bool caught = false;

        try {
            std::forward<F>(fn)();
        }
        catch (const char* error) {
            REQUIRE(std::string_view(error) == expected);
            caught = true;
        }

        REQUIRE(caught);
    }

    struct Tracked {
        int* alive{};
        int* destroyed{};
        uint64_t value{};

        Tracked(int& alive, int& destroyed, uint64_t value) {
            this->alive = &alive;
            this->destroyed = &destroyed;
            this->value = value;
            ++*this->alive;
        }

        ~Tracked() {
            --*alive;
            ++*destroyed;
        }
    };

    struct alignas(64) Throwing {
        uint64_t value{};

        Throwing(bool fail, uint64_t value) {
            this->value = value;
            if (fail)
                throw std::runtime_error("Construction failed");
        }
    };

    struct Forwarded {
        std::unique_ptr<int> value;
        int* reference{};

        Forwarded(std::unique_ptr<int>&& value, int& reference) {
            this->value = std::move(value);
            this->reference = &reference;
        }
    };

    template<size_t Alignment>
    struct alignas(Alignment) Aligned {
        uint64_t value{};
    };

    struct LargeObject {
        std::byte data[2041]{};
    };

    struct Reentrant {
        Reentrant(FreeListAllocator& allocator, uint64_t*& nested) {
            nested = allocator.construct<uint64_t>(0x12345678);
            throw std::runtime_error("Outer construction failed");
        }
    };

    struct Allocation {
        uint64_t start{};
        uint64_t bytes{};
        std::byte* ptr{};
        uint64_t seed{};
    };

    std::byte pattern(uint64_t seed, uint64_t index) {
        return static_cast<std::byte>((seed * 131 + index * 17 + (index >> 3)) & 255);
    }

    class ReferenceModel {
        FreeListAllocator& allocator_;
        std::byte* base_{};
        std::vector<uint8_t> occupied_;
        std::vector<Allocation> live_;
        uint64_t used_{};

        uint64_t expected(uint64_t bytes, uint64_t alignment) const {
            const auto need = rounded(bytes) / block_size;
            if (need > occupied_.size())
                return missing;

            for (uint64_t i = 0; i <= occupied_.size() - need; ++i) {
                auto addr = reinterpret_cast<uintptr_t>(base_ + i * block_size);
                if (addr % alignment != 0)
                    continue;

                bool free = true;
                for (uint64_t j = 0; j < need; ++j) {
                    if (occupied_[i + j]) {
                        free = false;
                        break;
                    }
                }

                if (free)
                    return i;
            }

            return missing;
        }

    public:
        explicit ReferenceModel(FreeListAllocator& allocator) : allocator_(allocator) {
            occupied_.resize(allocator.capacity() / block_size);
            base_ = static_cast<std::byte*>(allocator.allocate(8, 8));
            allocator.deallocate(base_);
        }

        void check() const {
            check_state(allocator_, used_, occupied_.size() * block_size);
        }

        size_t live_count() const {
            return live_.size();
        }

        void check_data(size_t index) const {
            const auto& a = live_[index];
            bool intact = true;
            for (uint64_t i = 0; i < a.bytes; ++i) {
                if (a.ptr[i] != pattern(a.seed, i)) {
                    intact = false;
                    break;
                }
            }
            REQUIRE(intact);
        }

        void check_all() const {
            for (size_t i = 0; i < live_.size(); ++i)
                check_data(i);
            check();
        }

        bool allocate(uint64_t bytes, uint64_t alignment, uint64_t seed) {
            auto start = expected(bytes, alignment);
            if (start == missing) {
                check_error([&] { allocator_.allocate(bytes, alignment); }, "Container overflow");
                check();
                return false;
            }

            auto ptr = static_cast<std::byte*>(allocator_.allocate(bytes, alignment));
            REQUIRE(ptr == base_ + start * block_size);
            REQUIRE(reinterpret_cast<uintptr_t>(ptr) % alignment == 0);

            auto need = rounded(bytes) / block_size;
            for (uint64_t j = 0; j < need; ++j) {
                REQUIRE(occupied_[start + j] == 0);
                occupied_[start + j] = 1;
            }

            for (uint64_t i = 0; i < bytes; ++i)
                ptr[i] = pattern(seed, i);

            live_.push_back({start, bytes, ptr, seed});
            used_ += rounded(bytes);
            check();
            return true;
        }

        void release(size_t index, bool check_double_free = false) {
            check_data(index);
            auto a = live_[index];
            allocator_.deallocate(a.ptr);
            auto need = rounded(a.bytes) / block_size;
            for (uint64_t i = 0; i < need; ++i) {
                REQUIRE(occupied_[a.start + i] == 1);
                occupied_[a.start + i] = 0;
            }
            used_ -= rounded(a.bytes);
            live_[index] = live_.back();
            live_.pop_back();
            if (check_double_free)
                check_error([&] { allocator_.deallocate(a.ptr); }, "Invalid pointer");
            check();
        }

        void drain() {
            while (!live_.empty())
                release(live_.size() - 1);
            check();
        }

        void reset() {
            check_all();
            allocator_.reset();
            std::fill(occupied_.begin(), occupied_.end(), uint8_t{0});
            live_.clear();
            used_ = 0;
            check();
        }
    };
}

TEST_CASE("FreeListAllocator class properties", "[free_list_allocator]") {
    STATIC_REQUIRE(std::is_default_constructible_v<FreeListAllocator>);
    STATIC_REQUIRE_FALSE(std::is_copy_constructible_v<FreeListAllocator>);
    STATIC_REQUIRE_FALSE(std::is_copy_assignable_v<FreeListAllocator>);
    STATIC_REQUIRE(std::is_nothrow_move_constructible_v<FreeListAllocator>);
    STATIC_REQUIRE(std::is_nothrow_move_assignable_v<FreeListAllocator>);
    STATIC_REQUIRE(std::is_nothrow_destructible_v<FreeListAllocator>);
    STATIC_REQUIRE(noexcept(std::declval<FreeListAllocator&>().reset()));
}

TEST_CASE("FreeListAllocator empty default state", "[free_list_allocator]") {
    FreeListAllocator allocator;
    check_state(allocator, 0, 0);
    check_error([&] { allocator.allocate(1, 8); }, "Container overflow");
    check_error([&] { allocator.deallocate(nullptr); }, "Invalid pointer");
    allocator.reset();
    check_state(allocator, 0, 0);
}

TEST_CASE("FreeListAllocator rejects capacity below one block", "[free_list_allocator]") {
    for (uint64_t bytes = 0; bytes < 8; ++bytes)
        check_error([&] { FreeListAllocator allocator(bytes); }, "Size less than block size");
}

TEST_CASE("FreeListAllocator capacity rounds down", "[free_list_allocator]") {
    for (uint64_t bytes = 8; bytes <= 1024; ++bytes) {
        FreeListAllocator allocator(bytes);
        check_state(allocator, 0, bytes / 8 * 8);
        auto ptr = allocator.allocate(1, 8);
        REQUIRE(reinterpret_cast<uintptr_t>(ptr) % 8 == 0);
        allocator.deallocate(ptr);
        check_state(allocator, 0, bytes / 8 * 8);
    }
}

TEST_CASE("FreeListAllocator rejects invalid request sizes", "[free_list_allocator]") {
    FreeListAllocator allocator(8192);
    auto ptr = allocator.allocate(1, 8);
    for (auto size : std::array<uint64_t, 6>{0, 2041, 2048, 65536, UINT64_MAX - 7, UINT64_MAX}) {
        check_error([&] { allocator.allocate(size, 8); }, "Invalid size");
        check_state(allocator, 8, 8192);
    }
    allocator.deallocate(ptr);
}

TEST_CASE("FreeListAllocator rejects invalid alignments", "[free_list_allocator]") {
    FreeListAllocator allocator(8192);
    for (auto alignment : std::array<uint64_t, 13>{0, 1, 2, 3, 4, 7, 9, 12, 15, 17, 63, 65, UINT64_MAX}) {
        check_error([&] { allocator.allocate(8, alignment); }, "Invalid alignment");
        check_state(allocator, 0, 8192);
    }
}

TEST_CASE("FreeListAllocator single block exhaustion and reuse", "[free_list_allocator]") {
    FreeListAllocator allocator(15);
    auto first = allocator.allocate(1, 8);
    check_state(allocator, 8, 8);
    for (int i = 0; i < 10; ++i)
        check_error([&] { allocator.allocate(1, 8); }, "Container overflow");
    allocator.deallocate(first);
    check_state(allocator, 0, 8);
    auto second = allocator.allocate(8, 8);
    REQUIRE(second == first);
    allocator.deallocate(second);
}

TEST_CASE("FreeListAllocator every request size from one to 2040", "[free_list_allocator]") {
    FreeListAllocator allocator(4080);
    auto base = allocator.allocate(8, 8);
    allocator.deallocate(base);

    for (uint64_t bytes = 1; bytes <= max_request; ++bytes) {
        auto ptr = static_cast<std::byte*>(allocator.allocate(bytes, 8));
        REQUIRE(ptr == base);
        check_state(allocator, rounded(bytes), 4080);
        std::memset(ptr, 0xA5, bytes);
        auto next = static_cast<std::byte*>(allocator.allocate(1, 8));
        REQUIRE(next == ptr + rounded(bytes));
        *next = std::byte{0x5A};
        REQUIRE(std::all_of(ptr, ptr + bytes, [](std::byte b) { return b == std::byte{0xA5}; }));
        allocator.deallocate(ptr);
        REQUIRE(*next == std::byte{0x5A});
        allocator.deallocate(next);
        check_state(allocator, 0, 4080);
    }
}

TEST_CASE("FreeListAllocator maximum request and all internal indices", "[free_list_allocator]") {
    FreeListAllocator allocator(4080);
    auto ptr = static_cast<std::byte*>(allocator.allocate(2040, 8));
    auto next = static_cast<std::byte*>(allocator.allocate(2040, 8));
    REQUIRE(next == ptr + 2040);
    check_state(allocator, 4080, 4080);
    for (uint64_t i = 1; i < 255; ++i) {
        check_error([&] { allocator.deallocate(ptr + i * 8); }, "Invalid pointer");
        check_error([&] { allocator.deallocate(next + i * 8); }, "Invalid pointer");
        check_state(allocator, 4080, 4080);
    }
    allocator.deallocate(ptr);
    allocator.deallocate(next);
    check_state(allocator, 0, 4080);
}

TEST_CASE("FreeListAllocator capacity beyond maximum single request", "[free_list_allocator]") {
    FreeListAllocator allocator(16384);
    ReferenceModel model(allocator);
    for (uint64_t i = 0; i < 8; ++i)
        REQUIRE(model.allocate(2040, 8, i));
    REQUIRE(model.allocate(64, 8, 9));
    REQUIRE_FALSE(model.allocate(1, 8, 10));
    model.check_all();
    model.drain();
}

TEST_CASE("FreeListAllocator first fit with separated holes", "[free_list_allocator]") {
    FreeListAllocator allocator(128);
    auto a = static_cast<std::byte*>(allocator.allocate(16, 8));
    auto b = allocator.allocate(8, 8);
    auto c = allocator.allocate(32, 8);
    auto d = allocator.allocate(8, 8);
    allocator.deallocate(a);
    allocator.deallocate(c);
    auto large = allocator.allocate(24, 8);
    REQUIRE(large == c);
    auto small = allocator.allocate(16, 8);
    REQUIRE(small == a);
    allocator.deallocate(b);
    allocator.deallocate(d);
    allocator.deallocate(large);
    allocator.deallocate(small);
    check_state(allocator, 0, 128);
}

TEST_CASE("FreeListAllocator external fragmentation rejects impossible requests", "[free_list_allocator]") {
    FreeListAllocator allocator(128);
    std::array<void*, 16> cells{};
    for (auto& cell : cells)
        cell = allocator.allocate(8, 8);
    for (size_t i = 0; i < cells.size(); i += 2)
        allocator.deallocate(cells[i]);
    check_state(allocator, 64, 128);
    for (int i = 0; i < 10; ++i)
        check_error([&] { allocator.allocate(9, 8); }, "Container overflow");
    check_state(allocator, 64, 128);
    for (size_t i = 1; i < cells.size(); i += 2)
        allocator.deallocate(cells[i]);
    REQUIRE(allocator.allocate(128, 8) == cells[0]);
    check_state(allocator, 128, 128);
}

TEST_CASE("FreeListAllocator adjacent free regions become a single range", "[free_list_allocator]") {
    FreeListAllocator allocator(128);
    std::array<void*, 4> ptrs{};
    for (auto& ptr : ptrs)
        ptr = allocator.allocate(32, 8);
    allocator.deallocate(ptrs[2]);
    allocator.deallocate(ptrs[0]);
    allocator.deallocate(ptrs[1]);
    auto merged = allocator.allocate(96, 8);
    REQUIRE(merged == ptrs[0]);
    check_state(allocator, 128, 128);
    allocator.deallocate(merged);
    allocator.deallocate(ptrs[3]);
}

TEST_CASE("FreeListAllocator partial reuse ignores stale continuation indices", "[free_list_allocator]") {
    FreeListAllocator allocator(2048);
    auto base = static_cast<std::byte*>(allocator.allocate(2040, 8));
    auto guard = static_cast<std::byte*>(allocator.allocate(8, 8));
    *guard = std::byte{0x7B};
    allocator.deallocate(base);
    auto first = allocator.allocate(1, 8);
    REQUIRE(first == base);
    auto second = allocator.allocate(2032, 8);
    REQUIRE(second == base + 8);
    check_state(allocator, 2048, 2048);
    REQUIRE(*guard == std::byte{0x7B});
    allocator.deallocate(second);
    allocator.deallocate(first);
    REQUIRE(allocator.allocate(2040, 8) == base);
    REQUIRE(*guard == std::byte{0x7B});
    allocator.deallocate(base);
    allocator.deallocate(guard);
}

TEST_CASE("FreeListAllocator rejects null foreign unaligned and interior addresses", "[free_list_allocator]") {
    FreeListAllocator allocator(128);
    FreeListAllocator other(128);
    auto ptr = static_cast<std::byte*>(allocator.allocate(32, 8));
    auto foreign = other.allocate(32, 8);
    int external = 3;
    for (void* invalid : std::array<void*, 9>{nullptr, foreign, &external, ptr + 1, ptr + 7, ptr + 8, ptr + 24, ptr + 32, ptr + 128}) {
        check_error([&] { allocator.deallocate(invalid); }, "Invalid pointer");
        check_state(allocator, 32, 128);
    }
    allocator.deallocate(ptr);
    other.deallocate(foreign);
}

TEST_CASE("FreeListAllocator rejects double free before address reuse", "[free_list_allocator]") {
    FreeListAllocator allocator(64);
    auto a = allocator.allocate(16, 8);
    auto b = allocator.allocate(16, 8);
    allocator.deallocate(a);
    for (int i = 0; i < 10; ++i)
        check_error([&] { allocator.deallocate(a); }, "Invalid pointer");
    check_state(allocator, 16, 64);
    allocator.deallocate(b);
    check_error([&] { allocator.deallocate(b); }, "Invalid pointer");
    check_state(allocator, 0, 64);
}

TEST_CASE("FreeListAllocator supports arbitrary nonzero multiples of eight for raw alignment", "[free_list_allocator]") {
    FreeListAllocator allocator(65536);
    ReferenceModel model(allocator);
    for (auto alignment : std::array<uint64_t, 18>{8, 16, 24, 32, 40, 48, 64, 72, 120, 128, 256, 504, 512, 1024, 2048, 4096, 8192, 16384}) {
        REQUIRE(model.allocate(1, alignment, alignment));
        REQUIRE(model.allocate(33, alignment, alignment + 1));
        model.check_all();
        model.drain();
    }
}

TEST_CASE("FreeListAllocator extreme raw alignments do not corrupt state", "[free_list_allocator]") {
    FreeListAllocator allocator(4096);
    ReferenceModel model(allocator);
    REQUIRE(model.allocate(8, 8, 1));
    for (auto alignment : std::array<uint64_t, 5>{UINT64_C(1) << 62, UINT64_C(1) << 63, (UINT64_C(1) << 63) + 8, UINT64_MAX - 15, UINT64_MAX - 7}) {
        model.allocate(8, alignment, alignment);
        model.check_all();
    }
    model.drain();
}

TEST_CASE("FreeListAllocator alignment holes remain available", "[free_list_allocator]") {
    FreeListAllocator allocator(1024);
    ReferenceModel model(allocator);
    REQUIRE(model.allocate(8, 8, 1));
    REQUIRE(model.allocate(32, 256, 2));
    REQUIRE(model.allocate(16, 8, 3));
    REQUIRE(model.allocate(64, 128, 4));
    model.check_all();
    model.drain();
}

TEST_CASE("FreeListAllocator alignment search skips occupied continuations", "[free_list_allocator]") {
    FreeListAllocator allocator(8192);
    ReferenceModel model(allocator);
    REQUIRE(model.allocate(2040, 8, 1));
    for (auto alignment : std::array<uint64_t, 10>{16, 24, 32, 40, 64, 120, 128, 256, 512, 1024}) {
        REQUIRE(model.allocate(17, alignment, alignment));
        model.release(1);
    }
    model.check_all();
    model.drain();
}

TEST_CASE("FreeListAllocator alignment can prevent allocation despite free capacity", "[free_list_allocator]") {
    FreeListAllocator allocator(256);
    ReferenceModel model(allocator);
    for (uint64_t i = 0; i < 32; ++i)
        REQUIRE(model.allocate(8, 8, i));
    for (size_t i = 31; i > 0; i -= 2) {
        model.release(i);
        if (i == 1)
            break;
    }
    REQUIRE_FALSE(model.allocate(16, 8, 1));
    model.allocate(8, 16, 2);
    model.allocate(8, 64, 3);
    model.check_all();
    model.drain();
}

TEST_CASE("FreeListAllocator external object lifetime management", "[free_list_allocator]") {
    FreeListAllocator allocator(256);
    int alive = 0;
    int destroyed = 0;
    auto raw = static_cast<Tracked*>(allocator.allocate(sizeof(Tracked), 8));
    auto ptr = std::construct_at(raw, alive, destroyed, 42);
    REQUIRE(alive == 1);
    REQUIRE(ptr->value == 42);
    std::destroy_at(ptr);
    REQUIRE(alive == 0);
    REQUIRE(destroyed == 1);
    check_state(allocator, rounded(sizeof(Tracked)), 256);
    allocator.deallocate(raw);
    check_state(allocator, 0, 256);
}

TEST_CASE("FreeListAllocator mixed types and nontrivial destruction", "[free_list_allocator]") {
    FreeListAllocator allocator(512);
    int alive = 0;
    int destroyed = 0;
    auto a = allocator.construct<uint8_t>(7);
    auto b = allocator.construct<Tracked>(alive, destroyed, 55);
    auto c = allocator.construct<double>(3.5);
    auto d = allocator.construct<Tracked>(alive, destroyed, 99);
    REQUIRE(alive == 2);
    check_state(allocator, 16 + 2 * rounded(sizeof(Tracked)), 512);
    allocator.destruct(b);
    REQUIRE(alive == 1);
    REQUIRE(destroyed == 1);
    REQUIRE(*a == 7);
    REQUIRE(*c == 3.5);
    REQUIRE(d->value == 99);
    allocator.destruct(d);
    allocator.destruct(a);
    allocator.destruct(c);
    REQUIRE(alive == 0);
    REQUIRE(destroyed == 2);
    check_state(allocator, 0, 512);
}

TEST_CASE("FreeListAllocator perfect forwarding and move only arguments", "[free_list_allocator]") {
    FreeListAllocator allocator(256);
    auto value = std::make_unique<int>(123);
    int ref = 9;
    auto ptr = allocator.construct<Forwarded>(std::move(value), ref);
    REQUIRE(value == nullptr);
    REQUIRE(*ptr->value == 123);
    REQUIRE(ptr->reference == &ref);
    ref = 11;
    REQUIRE(*ptr->reference == 11);
    allocator.destruct(ptr);
    check_state(allocator, 0, 256);
}

TEST_CASE("FreeListAllocator typed alignment from one through 1024", "[free_list_allocator]") {
    FreeListAllocator allocator(16384);
    auto check = [&]<size_t Alignment>() {
        auto guard = allocator.construct<uint8_t>(19);
        auto ptr = allocator.construct<Aligned<Alignment>>();
        REQUIRE(reinterpret_cast<uintptr_t>(ptr) % Alignment == 0);
        ptr->value = Alignment;
        REQUIRE(ptr->value == Alignment);
        REQUIRE(*guard == 19);
        allocator.destruct(guard);
        allocator.destruct(ptr);
        check_state(allocator, 0, 16384);
    };
    auto small = allocator.construct<char>('x');
    REQUIRE(*small == 'x');
    allocator.destruct(small);
    check.template operator()<8>();
    check.template operator()<16>();
    check.template operator()<32>();
    check.template operator()<64>();
    check.template operator()<128>();
    check.template operator()<256>();
    check.template operator()<512>();
    check.template operator()<1024>();
}

TEST_CASE("FreeListAllocator rejects oversized typed objects", "[free_list_allocator]") {
    FreeListAllocator allocator(8192);
    check_error([&] { allocator.construct<LargeObject>(); }, "Invalid size");
    check_error([&] { allocator.construct<Aligned<2048>>(); }, "Invalid size");
    check_state(allocator, 0, 8192);
}

TEST_CASE("FreeListAllocator throwing constructors restore fragmented storage", "[free_list_allocator]") {
    FreeListAllocator allocator(1024);
    auto guard = allocator.construct<uint64_t>(1234);
    auto expected = allocator.construct<Throwing>(false, 1);
    allocator.destruct(expected);
    for (int i = 0; i < 100; ++i) {
        REQUIRE_THROWS_AS(allocator.construct<Throwing>(true, 2), std::runtime_error);
        check_state(allocator, 8, 1024);
        REQUIRE(*guard == 1234);
    }
    auto ptr = allocator.construct<Throwing>(false, 3);
    REQUIRE(ptr == expected);
    REQUIRE(ptr->value == 3);
    allocator.destruct(guard);
    allocator.destruct(ptr);
    check_state(allocator, 0, 1024);
}

TEST_CASE("FreeListAllocator nested allocation survives outer construction failure", "[free_list_allocator]") {
    FreeListAllocator allocator(128);
    uint64_t* nested = nullptr;
    REQUIRE_THROWS_AS(allocator.construct<Reentrant>(allocator, nested), std::runtime_error);
    REQUIRE(nested != nullptr);
    REQUIRE(*nested == 0x12345678);
    check_state(allocator, 8, 128);
    auto replacement = allocator.allocate(sizeof(Reentrant), 8);
    REQUIRE(replacement != nested);
    allocator.deallocate(replacement);
    allocator.destruct(nested);
    check_state(allocator, 0, 128);
}

TEST_CASE("FreeListAllocator validates destruct before invoking destructor", "[free_list_allocator]") {
    FreeListAllocator allocator(256);
    int alive = 0;
    int destroyed = 0;
    Tracked external(alive, destroyed, 10);
    auto ptr = allocator.construct<Tracked>(alive, destroyed, 20);
    check_error([&] { allocator.destruct(&external); }, "Invalid pointer");
    check_error([&] { allocator.destruct<Tracked>(nullptr); }, "Invalid pointer");
    REQUIRE(alive == 2);
    REQUIRE(destroyed == 0);
    allocator.destruct(ptr);
    check_error([&] { allocator.destruct(ptr); }, "Invalid pointer");
    REQUIRE(alive == 1);
    REQUIRE(destroyed == 1);
    check_state(allocator, 0, 256);
}

TEST_CASE("FreeListAllocator reset restores fragmented raw storage", "[free_list_allocator]") {
    FreeListAllocator allocator(4080);
    ReferenceModel model(allocator);
    for (int cycle = 0; cycle < 32; ++cycle) {
        REQUIRE(model.allocate(2040, 8, cycle));
        REQUIRE(model.allocate(17, 64, cycle + 1));
        REQUIRE(model.allocate(23, 8, cycle + 2));
        model.release(1);
        model.reset();
        REQUIRE(model.allocate(2040, 8, 1));
        REQUIRE(model.allocate(2040, 8, 2));
        model.check_all();
        model.reset();
    }
    allocator.reset();
    check_state(allocator, 0, 4080);
}

TEST_CASE("FreeListAllocator reset after explicit object destruction", "[free_list_allocator]") {
    FreeListAllocator allocator(256);
    int alive = 0;
    int destroyed = 0;
    auto ptr = allocator.construct<Tracked>(alive, destroyed, 17);
    std::destroy_at(ptr);
    allocator.reset();
    REQUIRE(alive == 0);
    REQUIRE(destroyed == 1);
    check_state(allocator, 0, 256);
    auto again = allocator.construct<Tracked>(alive, destroyed, 18);
    REQUIRE(again == ptr);
    allocator.destruct(again);
}

TEST_CASE("FreeListAllocator move construction preserves holes and live objects", "[free_list_allocator]") {
    FreeListAllocator source(256);
    auto a = source.construct<uint64_t>(12);
    auto b = source.construct<uint64_t>(34);
    auto c = source.construct<uint64_t>(56);
    source.destruct(b);
    FreeListAllocator target(std::move(source));
    check_state(target, 16, 256);
    REQUIRE(*a == 12);
    REQUIRE(*c == 56);
    auto d = target.construct<uint64_t>(78);
    REQUIRE(d == b);
    target.destruct(a);
    target.destruct(c);
    target.destruct(d);
    check_state(target, 0, 256);
}

TEST_CASE("FreeListAllocator move assignment transfers fragmented storage", "[free_list_allocator]") {
    FreeListAllocator source(512);
    FreeListAllocator target(128);
    target.allocate(32, 8);
    auto a = source.construct<uint64_t>(1);
    auto b = source.allocate(24, 8);
    auto c = source.construct<uint64_t>(2);
    source.deallocate(b);
    target = std::move(source);
    check_state(target, 16, 512);
    REQUIRE(*a == 1);
    REQUIRE(*c == 2);
    REQUIRE(target.allocate(24, 8) == b);
    target.deallocate(b);
    target.destruct(a);
    target.destruct(c);
    check_state(target, 0, 512);
}

TEST_CASE("FreeListAllocator moves empty and fully allocated instances", "[free_list_allocator]") {
    FreeListAllocator empty;
    FreeListAllocator moved(std::move(empty));
    check_state(moved, 0, 0);
    FreeListAllocator full(16);
    auto ptr = full.allocate(16, 8);
    moved = std::move(full);
    check_state(moved, 16, 16);
    check_error([&] { moved.allocate(1, 8); }, "Container overflow");
    moved.deallocate(ptr);
    check_state(moved, 0, 16);
    FreeListAllocator vacant;
    moved = std::move(vacant);
    check_state(moved, 0, 0);
}

TEST_CASE("FreeListAllocator self move assignment retains storage", "[free_list_allocator]") {
    FreeListAllocator allocator(128);
    auto a = allocator.construct<uint64_t>(234);
    auto b = allocator.allocate(24, 8);
    auto& alias = allocator;
    allocator = std::move(alias);
    check_state(allocator, 32, 128);
    REQUIRE(*a == 234);
    allocator.deallocate(b);
    allocator.destruct(a);
    check_state(allocator, 0, 128);
}

TEST_CASE("FreeListAllocator instances are independent", "[free_list_allocator]") {
    FreeListAllocator a(128);
    FreeListAllocator b(128);
    auto p = a.construct<uint64_t>(1);
    auto q = b.construct<uint64_t>(2);
    REQUIRE(p != q);
    check_error([&] { a.deallocate(q); }, "Invalid pointer");
    check_error([&] { b.deallocate(p); }, "Invalid pointer");
    a.destruct(p);
    a.reset();
    REQUIRE(*q == 2);
    check_state(b, 8, 128);
    b.destruct(q);
}

TEST_CASE("FreeListAllocator exhaustive occupancy patterns and first fit", "[free_list_allocator][stress]") {
    constexpr uint64_t cells = 8;
    FreeListAllocator allocator(cells * 8);
    ReferenceModel model(allocator);
    for (uint64_t mask = 0; mask < (UINT64_C(1) << cells); ++mask) {
        INFO("Occupancy mask: " << mask);
        for (uint64_t i = 0; i < cells; ++i)
            REQUIRE(model.allocate(8, 8, i));
        for (uint64_t i = cells; i != 0; --i) {
            if ((mask & (UINT64_C(1) << (i - 1))) == 0)
                model.release(static_cast<size_t>(i - 1));
        }
        for (auto alignment : std::array<uint64_t, 4>{8, 16, 24, 32}) {
            for (uint64_t blocks = 1; blocks <= cells; ++blocks) {
                INFO("Blocks: " << blocks << ", alignment: " << alignment);
                if (model.allocate(blocks * 8 - 3, alignment, mask + blocks))
                    model.release(model.live_count() - 1);
                model.check_all();
            }
        }
        model.drain();
    }
}

TEST_CASE("FreeListAllocator all release permutations of six variable sized allocations", "[free_list_allocator][stress]") {
    FreeListAllocator allocator(256);
    std::array<size_t, 6> order{0, 1, 2, 3, 4, 5};
    std::array<uint64_t, 6> sizes{1, 9, 17, 25, 33, 41};
    uint64_t cycles = 0;
    do {
        std::array<std::byte*, 6> ptrs{};
        uint64_t used = 0;
        for (size_t i = 0; i < ptrs.size(); ++i) {
            ptrs[i] = static_cast<std::byte*>(allocator.allocate(sizes[i], 8));
            std::memset(ptrs[i], static_cast<int>(i + 1), sizes[i]);
            used += rounded(sizes[i]);
        }
        std::array<bool, 6> alive{true, true, true, true, true, true};
        for (auto index : order) {
            allocator.deallocate(ptrs[index]);
            alive[index] = false;
            used -= rounded(sizes[index]);
            check_state(allocator, used, 256);
            for (size_t i = 0; i < ptrs.size(); ++i) {
                if (alive[i]) {
                    auto expected = static_cast<std::byte>(i + 1);
                    REQUIRE(std::all_of(ptrs[i], ptrs[i] + sizes[i], [&](std::byte b) { return b == expected; }));
                }
            }
        }
        auto whole = allocator.allocate(256, 8);
        REQUIRE(whole == ptrs[0]);
        allocator.deallocate(whole);
        ++cycles;
    } while (std::next_permutation(order.begin(), order.end()));
    REQUIRE(cycles == 720);
    check_state(allocator, 0, 256);
}

TEST_CASE("FreeListAllocator randomized independent first fit and occupancy model", "[free_list_allocator][stress]") {
    constexpr uint64_t iterations = 8192;
    constexpr std::array<uint64_t, 8> capacities{8, 24, 64, 248, 2040, 2056, 8192, 32768};
    constexpr std::array<uint64_t, 14> alignments{8, 8, 8, 16, 24, 32, 40, 64, 72, 128, 256, 512, 1024, 2048};
    for (auto capacity : capacities) {
        INFO("Capacity: " << capacity);
        FreeListAllocator allocator(capacity);
        ReferenceModel model(allocator);
        std::mt19937_64 random(UINT64_C(0x7e1324be9d2c68a1) ^ capacity);
        for (uint64_t i = 0; i < iterations; ++i) {
            auto action = random() % 100;
            if (action < 59 || model.live_count() == 0) {
                auto bytes = random() % 100 < 80 ? 1 + random() % 64 : 1 + random() % max_request;
                auto alignment = alignments[random() % alignments.size()];
                model.allocate(bytes, alignment, random());
            }
            else if (action < 96) {
                auto index = static_cast<size_t>(random() % model.live_count());
                model.release(index, i % 7 == 0);
            }
            else if (action < 99) {
                check_error([&] { allocator.allocate(2041, 8); }, "Invalid size");
                check_error([&] { allocator.allocate(1, 7); }, "Invalid alignment");
                check_error([&] { allocator.deallocate(nullptr); }, "Invalid pointer");
                model.check();
            }
            else {
                model.reset();
            }
            if (i % 31 == 0)
                model.check_all();
        }
        model.check_all();
        model.drain();
        uint64_t remaining = capacity;
        while (remaining != 0) {
            auto bytes = remaining > max_request ? max_request : remaining;
            REQUIRE(model.allocate(bytes, 8, remaining));
            remaining -= bytes;
        }
        REQUIRE_FALSE(model.allocate(1, 8, 0));
        model.check_all();
        model.drain();
    }
}

TEST_CASE("FreeListAllocator large fragmented area retains every live byte", "[free_list_allocator][stress]") {
    constexpr uint64_t cells = 65536;
    constexpr uint64_t bytes = cells * 8;
    constexpr uint64_t groups = cells / 8;
    constexpr uint64_t cycles = 8;
    FreeListAllocator allocator(bytes);
    std::vector<std::byte*> pointers(groups);
    std::vector<uint64_t> seeds(groups);
    auto base = static_cast<std::byte*>(allocator.allocate(8, 8));
    allocator.deallocate(base);
    for (uint64_t i = 0; i < groups; ++i) {
        pointers[i] = static_cast<std::byte*>(allocator.allocate(64, 8));
        REQUIRE(pointers[i] == base + i * 64);
        seeds[i] = i;
        for (uint64_t j = 0; j < 64; ++j)
            pointers[i][j] = pattern(seeds[i], j);
    }
    check_state(allocator, bytes, bytes);
    for (uint64_t cycle = 0; cycle < cycles; ++cycle) {
        auto parity = cycle % 2;
        for (uint64_t i = parity; i < groups; i += 2)
            allocator.deallocate(pointers[i]);
        check_state(allocator, bytes / 2, bytes);
        check_error([&] { allocator.allocate(65, 8); }, "Container overflow");
        for (uint64_t i = parity; i < groups; i += 2) {
            auto first = static_cast<std::byte*>(allocator.allocate(9, 8));
            auto second = static_cast<std::byte*>(allocator.allocate(48, 8));
            REQUIRE(first == pointers[i]);
            REQUIRE(second == first + 16);
            std::memset(first, 0xA7, 9);
            std::memset(second, 0x39, 48);
        }
        check_state(allocator, bytes, bytes);
        for (uint64_t i = parity; i < groups; i += 2) {
            REQUIRE(std::all_of(pointers[i], pointers[i] + 9, [](std::byte b) { return b == std::byte{0xA7}; }));
            REQUIRE(std::all_of(pointers[i] + 16, pointers[i] + 64, [](std::byte b) { return b == std::byte{0x39}; }));
            allocator.deallocate(pointers[i] + 16);
            allocator.deallocate(pointers[i]);
        }
        for (uint64_t i = parity; i < groups; i += 2) {
            REQUIRE(allocator.allocate(64, 8) == pointers[i]);
            seeds[i] = i + (cycle + 1) * groups;
            for (uint64_t j = 0; j < 64; ++j)
                pointers[i][j] = pattern(seeds[i], j);
        }
        for (uint64_t i = 0; i < groups; ++i) {
            bool intact = true;
            for (uint64_t j = 0; j < 64; ++j) {
                if (pointers[i][j] != pattern(seeds[i], j)) {
                    intact = false;
                    break;
                }
            }
            REQUIRE(intact);
        }
        check_state(allocator, bytes, bytes);
    }
    for (uint64_t i = groups; i != 0; --i)
        allocator.deallocate(pointers[i - 1]);
    check_state(allocator, 0, bytes);
    uint64_t offset = 0;
    while (offset != bytes) {
        auto amount = bytes - offset > max_request ? max_request : bytes - offset;
        REQUIRE(allocator.allocate(amount, 8) == base + offset);
        offset += amount;
    }
    check_state(allocator, bytes, bytes);
    allocator.reset();
    check_state(allocator, 0, bytes);
}
