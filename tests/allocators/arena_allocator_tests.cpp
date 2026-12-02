#include <catch2/catch_test_macros.hpp>
#include <allocators/ArenaAllocator.hpp>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using QProj::Allocator::ArenaAllocator;

namespace {
    struct Tracked {
        int* alive{};
        int* destroyed{};
        int value{};

        Tracked(int& alive, int& destroyed, int value) {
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

        explicit Throwing(bool fail, uint64_t value) {
            this->value = value;

            if (fail)
                throw std::runtime_error("Construction failed");
        }
    };

    template<size_t Alignment>
    struct alignas(Alignment) Aligned {
        uint64_t value{};
    };

    struct Forwarded {
        std::unique_ptr<int> value;
        int* reference{};

        Forwarded(std::unique_ptr<int>&& value, int& reference) {
            this->value = std::move(value);
            this->reference = &reference;
        }
    };

    struct Allocation {
        std::byte* ptr{};
        size_t size{};
        std::byte pattern{};
    };

    void check_state(const ArenaAllocator& allocator, uint64_t used, uint64_t capacity) {
        REQUIRE(allocator.size() == used);
        REQUIRE(allocator.capacity() == capacity);
        REQUIRE(allocator.remaining() == capacity - used);
    }

    std::byte* get_base(ArenaAllocator& allocator) {
        auto ptr = static_cast<std::byte*>(allocator.allocate(allocator.capacity(), 1));
        allocator.reset();
        return ptr;
    }

    size_t reference_offset(std::byte* base, size_t capacity, size_t offset, size_t size, size_t alignment) {
        void* ptr = base + offset;
        size_t space = capacity - offset;

        if (!std::align(alignment, size, ptr, space))
            return capacity + 1;

        return static_cast<std::byte*>(ptr) - base;
    }

    template<size_t Alignment>
    void check_aligned_object(ArenaAllocator& allocator, uint64_t value) {
        auto ptr = allocator.construct<Aligned<Alignment>>(value);

        REQUIRE(reinterpret_cast<uintptr_t>(ptr) % Alignment == 0);
        REQUIRE(ptr->value == value);

        allocator.destruct(ptr);
    }
}

TEST_CASE("ArenaAllocator object semantics", "[arena_allocator]") {
    STATIC_REQUIRE(std::is_default_constructible_v<ArenaAllocator>);
    STATIC_REQUIRE(std::is_constructible_v<ArenaAllocator, uint64_t>);
    STATIC_REQUIRE_FALSE(std::is_convertible_v<uint64_t, ArenaAllocator>);
    STATIC_REQUIRE_FALSE(std::is_copy_constructible_v<ArenaAllocator>);
    STATIC_REQUIRE_FALSE(std::is_copy_assignable_v<ArenaAllocator>);
    STATIC_REQUIRE(std::is_nothrow_move_constructible_v<ArenaAllocator>);
    STATIC_REQUIRE(std::is_nothrow_move_assignable_v<ArenaAllocator>);
}

TEST_CASE("ArenaAllocator default construction", "[arena_allocator]") {
    ArenaAllocator allocator;

    check_state(allocator, 0, 0);
    REQUIRE_THROWS_AS(allocator.allocate(1, 1), const char*);
    REQUIRE_THROWS_AS(allocator.construct<int>(10), const char*);
    allocator.deallocate(nullptr);
    allocator.reset();
    check_state(allocator, 0, 0);
}

TEST_CASE("ArenaAllocator zero capacity", "[arena_allocator]") {
    REQUIRE_THROWS_AS(ArenaAllocator(0), const char*);
}

TEST_CASE("ArenaAllocator initial capacities", "[arena_allocator]") {
    for (uint64_t capacity : {1, 2, 3, 7, 16, 63, 64, 65, 4096, 65536}) {
        ArenaAllocator allocator(capacity);
        check_state(allocator, 0, capacity);
    }
}

TEST_CASE("ArenaAllocator rejects zero size", "[arena_allocator]") {
    ArenaAllocator allocator(256);
    allocator.allocate(3, 1);

    for (uint64_t alignment : {1, 2, 4, 8, 16, 64, 256}) {
        REQUIRE_THROWS_AS(allocator.allocate(0, alignment), const char*);
        check_state(allocator, 3, 256);
    }
}

TEST_CASE("ArenaAllocator rejects invalid alignment", "[arena_allocator]") {
    ArenaAllocator allocator(256);
    allocator.allocate(7, 1);

    const std::array<uint64_t, 12> alignments{0, 3, 5, 6, 7, 9, 15, 24, 63, 129, UINT64_MAX - 1, UINT64_MAX};

    for (auto alignment : alignments) {
        REQUIRE_THROWS_AS(allocator.allocate(1, alignment), const char*);
        check_state(allocator, 7, 256);
    }
}

TEST_CASE("ArenaAllocator single byte capacity", "[arena_allocator]") {
    ArenaAllocator allocator(1);
    auto ptr = allocator.construct<std::byte>(std::byte{0xA5});

    REQUIRE(*ptr == std::byte{0xA5});
    check_state(allocator, 1, 1);

    for (int i = 0; i < 16; ++i) {
        REQUIRE_THROWS_AS(allocator.allocate(1, 1), const char*);
        check_state(allocator, 1, 1);
    }

    allocator.destruct(ptr);
    allocator.reset();
    check_state(allocator, 0, 1);
    REQUIRE(allocator.allocate(1, 1) == ptr);
}

TEST_CASE("ArenaAllocator exact capacity allocation", "[arena_allocator]") {
    ArenaAllocator allocator(4096);
    auto ptr = static_cast<std::byte*>(allocator.allocate(4096, 1));

    REQUIRE(ptr != nullptr);
    std::fill_n(ptr, 4096, std::byte{0x5A});
    check_state(allocator, 4096, 4096);
    REQUIRE_THROWS_AS(allocator.allocate(1, 1), const char*);
    REQUIRE_THROWS_AS(allocator.allocate(1, 64), const char*);
    REQUIRE(std::all_of(ptr, ptr + 4096, [](std::byte value) { return value == std::byte{0x5A}; }));
    check_state(allocator, 4096, 4096);
}

TEST_CASE("ArenaAllocator sequential byte allocations", "[arena_allocator]") {
    ArenaAllocator allocator(1024);
    auto base = get_base(allocator);

    for (size_t i = 0; i < 1024; ++i) {
        auto ptr = static_cast<std::byte*>(allocator.allocate(1, 1));
        REQUIRE(ptr == base + i);
        *ptr = std::byte{static_cast<unsigned char>(i % 251)};
        check_state(allocator, i + 1, 1024);
    }

    for (size_t i = 0; i < 1024; ++i)
        REQUIRE(base[i] == std::byte{static_cast<unsigned char>(i % 251)});
}

TEST_CASE("ArenaAllocator variable raw allocation sizes", "[arena_allocator]") {
    ArenaAllocator allocator(4096);
    auto base = get_base(allocator);
    size_t used = 0;
    const std::array<size_t, 12> sizes{1, 3, 5, 7, 11, 16, 31, 64, 127, 255, 513, 1024};

    for (auto size : sizes) {
        REQUIRE(allocator.allocate(size, 1) == base + used);
        used += size;
        check_state(allocator, used, 4096);
    }

    REQUIRE(allocator.allocate(4096 - used, 1) == base + used);
    check_state(allocator, 4096, 4096);
}

TEST_CASE("ArenaAllocator already aligned address has no padding", "[arena_allocator]") {
    ArenaAllocator allocator(8192);
    auto base = get_base(allocator);

    for (size_t alignment = 1; alignment <= 4096; alignment *= 2) {
        allocator.reset();
        auto expected = reference_offset(base, 8192, 0, alignment, alignment);
        REQUIRE(expected <= 8192 - alignment);
        auto first = static_cast<std::byte*>(allocator.allocate(alignment, alignment));
        REQUIRE(first == base + expected);
        auto before = allocator.size();
        REQUIRE(allocator.allocate(1, alignment) == base + before);
        check_state(allocator, before + 1, 8192);
    }
}

TEST_CASE("ArenaAllocator exhaustive padding residues", "[arena_allocator]") {
    ArenaAllocator allocator(4096);
    auto base = get_base(allocator);

    for (size_t alignment = 1; alignment <= 1024; alignment *= 2) {
        for (size_t offset = 0; offset < alignment; ++offset) {
            allocator.reset();

            if (offset != 0)
                allocator.allocate(offset, 1);

            auto expected = reference_offset(base, 4096, offset, 3, alignment);
            REQUIRE(expected <= 4093);
            auto ptr = static_cast<std::byte*>(allocator.allocate(3, alignment));
            REQUIRE(ptr == base + expected);
            REQUIRE(reinterpret_cast<uintptr_t>(ptr) % alignment == 0);
            check_state(allocator, expected + 3, 4096);
        }
    }
}

TEST_CASE("ArenaAllocator exact fit including padding", "[arena_allocator]") {
    ArenaAllocator allocator(256);
    auto base = get_base(allocator);
    auto aligned = reference_offset(base, 256, 1, 1, 64);
    REQUIRE(aligned <= 255);
    allocator.allocate(1, 1);

    auto ptr = allocator.allocate(256 - aligned, 64);
    REQUIRE(ptr == base + aligned);
    check_state(allocator, 256, 256);
}

TEST_CASE("ArenaAllocator rejects allocation when only padding prevents fit", "[arena_allocator]") {
    ArenaAllocator allocator(256);
    auto base = get_base(allocator);
    auto aligned = reference_offset(base, 256, 0, 1, 64);
    REQUIRE(aligned <= 255);
    auto prefix = aligned + 1;
    REQUIRE(prefix < 256);
    allocator.allocate(prefix, 1);
    auto remaining = allocator.remaining();

    for (int i = 0; i < 8; ++i) {
        REQUIRE_THROWS_AS(allocator.allocate(remaining, 64), const char*);
        check_state(allocator, prefix, 256);
    }

    REQUIRE(allocator.allocate(remaining, 1) == base + prefix);
    check_state(allocator, 256, 256);
}

TEST_CASE("ArenaAllocator oversized allocation preserves state", "[arena_allocator]") {
    ArenaAllocator allocator(128);
    auto base = get_base(allocator);
    allocator.allocate(17, 1);

    const std::array<uint64_t, 5> sizes{112, 128, 129, UINT64_MAX / 2, UINT64_MAX};

    for (auto size : sizes) {
        REQUIRE_THROWS_AS(allocator.allocate(size, 1), const char*);
        REQUIRE_THROWS_AS(allocator.allocate(size, 64), const char*);
        check_state(allocator, 17, 128);
    }

    REQUIRE(allocator.allocate(111, 1) == base + 17);
}

TEST_CASE("ArenaAllocator extreme alignment arithmetic", "[arena_allocator]") {
    ArenaAllocator allocator(128);
    auto base = get_base(allocator);
    allocator.allocate(7, 1);
    const std::array<uint64_t, 3> alignments{uint64_t{1} << 32, uint64_t{1} << 62, uint64_t{1} << 63};

    for (auto alignment : alignments) {
        auto address = reinterpret_cast<uintptr_t>(base + 7);
        auto remainder = address & (alignment - 1);
        auto padding = remainder == 0 ? 0 : alignment - remainder;

        if (padding > 120) {
            REQUIRE_THROWS_AS(allocator.allocate(1, alignment), const char*);
            check_state(allocator, 7, 128);
        }
        else {
            REQUIRE(allocator.allocate(1, alignment) == base + 7 + padding);
            check_state(allocator, 8 + padding, 128);
            allocator.reset();
            allocator.allocate(7, 1);
        }
    }
}

TEST_CASE("ArenaAllocator deallocate does not reclaim memory", "[arena_allocator]") {
    ArenaAllocator allocator(128);
    auto base = get_base(allocator);
    auto first = allocator.allocate(7, 1);
    auto second = allocator.allocate(9, 1);

    allocator.deallocate(first);
    allocator.deallocate(second);
    check_state(allocator, 16, 128);
    REQUIRE(allocator.allocate(1, 1) == base + 16);
}

TEST_CASE("ArenaAllocator mixed constructed types", "[arena_allocator]") {
    ArenaAllocator allocator(1024);
    auto base = get_base(allocator);
    auto p1 = allocator.construct<char>('Q');
    auto p2 = allocator.construct<uint64_t>(0x123456789ABCDEF0ULL);
    auto p3 = allocator.construct<double>(3.125);
    auto p4 = allocator.construct<std::string>("ArenaAllocator");
    auto p5 = allocator.construct<std::array<int, 4>>(std::array<int, 4>{1, 2, 3, 4});

    REQUIRE(static_cast<void*>(p1) == base);
    REQUIRE(reinterpret_cast<uintptr_t>(p2) % alignof(uint64_t) == 0);
    REQUIRE(reinterpret_cast<uintptr_t>(p3) % alignof(double) == 0);
    REQUIRE(reinterpret_cast<uintptr_t>(p4) % alignof(std::string) == 0);
    REQUIRE(reinterpret_cast<uintptr_t>(p5) % alignof(std::array<int, 4>) == 0);
    REQUIRE(*p1 == 'Q');
    REQUIRE(*p2 == 0x123456789ABCDEF0ULL);
    REQUIRE(*p3 == 3.125);
    REQUIRE(*p4 == "ArenaAllocator");
    REQUIRE((*p5 == std::array<int, 4>{1, 2, 3, 4}));

    size_t expected = 0;
    expected = reference_offset(base, 1024, expected, sizeof(char), alignof(char)) + sizeof(char);
    expected = reference_offset(base, 1024, expected, sizeof(uint64_t), alignof(uint64_t)) + sizeof(uint64_t);
    expected = reference_offset(base, 1024, expected, sizeof(double), alignof(double)) + sizeof(double);
    expected = reference_offset(base, 1024, expected, sizeof(std::string), alignof(std::string)) + sizeof(std::string);
    expected = reference_offset(base, 1024, expected, sizeof(std::array<int, 4>), alignof(std::array<int, 4>)) + sizeof(std::array<int, 4>);
    check_state(allocator, expected, 1024);

    allocator.destruct(p2);
    allocator.destruct(p4);
    allocator.destruct(p1);
    allocator.destruct(p5);
    allocator.destruct(p3);
    check_state(allocator, expected, 1024);
}

TEST_CASE("ArenaAllocator explicit lifetime management", "[arena_allocator]") {
    ArenaAllocator allocator(1024);
    int alive = 0;
    int destroyed = 0;
    auto first = allocator.construct<Tracked>(alive, destroyed, 10);
    auto raw = allocator.allocate(sizeof(Tracked), alignof(Tracked));
    auto second = std::construct_at(static_cast<Tracked*>(raw), alive, destroyed, 20);
    auto third = allocator.construct<Tracked>(alive, destroyed, 30);
    auto used = allocator.size();

    REQUIRE(alive == 3);
    REQUIRE(first->value == 10);
    REQUIRE(second->value == 20);
    REQUIRE(third->value == 30);

    allocator.destruct(second);
    std::destroy_at(first);
    allocator.destruct(third);
    REQUIRE(alive == 0);
    REQUIRE(destroyed == 3);
    check_state(allocator, used, 1024);
    allocator.reset();
    check_state(allocator, 0, 1024);
}

TEST_CASE("ArenaAllocator perfect forwarding", "[arena_allocator]") {
    ArenaAllocator allocator(256);
    auto value = std::make_unique<int>(42);
    int reference = 17;
    auto ptr = allocator.construct<Forwarded>(std::move(value), reference);

    REQUIRE(value == nullptr);
    REQUIRE(*ptr->value == 42);
    REQUIRE(ptr->reference == &reference);
    reference = 99;
    REQUIRE(*ptr->reference == 99);
    allocator.destruct(ptr);
}

TEST_CASE("ArenaAllocator value initialization", "[arena_allocator]") {
    ArenaAllocator allocator(128);
    auto first = allocator.construct<uint64_t>();
    auto second = allocator.construct<std::array<int, 4>>();

    REQUIRE(*first == 0);
    REQUIRE((*second == std::array<int, 4>{}));
    allocator.destruct(second);
    allocator.destruct(first);
}

TEST_CASE("ArenaAllocator over-aligned object construction", "[arena_allocator]") {
    ArenaAllocator allocator(32768);
    allocator.allocate(3, 1);

    check_aligned_object<16>(allocator, 16);
    check_aligned_object<32>(allocator, 32);
    check_aligned_object<64>(allocator, 64);
    check_aligned_object<128>(allocator, 128);
    check_aligned_object<256>(allocator, 256);
    check_aligned_object<512>(allocator, 512);
    check_aligned_object<1024>(allocator, 1024);
    check_aligned_object<4096>(allocator, 4096);
    REQUIRE(allocator.size() + allocator.remaining() == allocator.capacity());
}

TEST_CASE("ArenaAllocator failed construction rolls back alignment padding", "[arena_allocator]") {
    ArenaAllocator allocator(1024);
    auto base = get_base(allocator);
    auto aligned = reference_offset(base, 1024, 0, 1, alignof(Throwing));
    REQUIRE(aligned < 1024);
    auto prefix = aligned + 1;
    auto raw = static_cast<std::byte*>(allocator.allocate(prefix, 1));
    std::fill_n(raw, prefix, std::byte{0xCB});
    auto expected = reference_offset(base, 1024, prefix, sizeof(Throwing), alignof(Throwing));
    REQUIRE(expected > prefix);
    REQUIRE(expected <= 1024 - sizeof(Throwing));

    for (int i = 0; i < 32; ++i) {
        REQUIRE_THROWS_AS(allocator.construct<Throwing>(true, 77), std::runtime_error);
        check_state(allocator, prefix, 1024);
        REQUIRE(std::all_of(raw, raw + prefix, [](std::byte value) { return value == std::byte{0xCB}; }));
    }

    auto ptr = allocator.construct<Throwing>(false, 99);
    REQUIRE(static_cast<void*>(ptr) == base + expected);
    REQUIRE(ptr->value == 99);
    check_state(allocator, expected + sizeof(Throwing), 1024);
    allocator.destruct(ptr);
}

TEST_CASE("ArenaAllocator failed construction without padding", "[arena_allocator]") {
    ArenaAllocator allocator(512);
    auto base = get_base(allocator);
    auto aligned = reference_offset(base, 512, 0, 1, alignof(Throwing));
    REQUIRE(aligned < 512);

    if (aligned != 0)
        allocator.allocate(aligned, 1);

    REQUIRE_THROWS_AS(allocator.construct<Throwing>(true, 1), std::runtime_error);
    check_state(allocator, aligned, 512);
    auto ptr = allocator.construct<Throwing>(false, 2);
    REQUIRE(static_cast<void*>(ptr) == base + aligned);
    REQUIRE(ptr->value == 2);
    allocator.destruct(ptr);
}

TEST_CASE("ArenaAllocator construct fails before invoking constructor on exhaustion", "[arena_allocator]") {
    ArenaAllocator allocator(1);
    int alive = 0;
    int destroyed = 0;

    REQUIRE_THROWS_AS(allocator.construct<Tracked>(alive, destroyed, 1), const char*);
    REQUIRE(alive == 0);
    REQUIRE(destroyed == 0);
    check_state(allocator, 0, 1);
}

TEST_CASE("ArenaAllocator reset preserves base address and capacity", "[arena_allocator]") {
    ArenaAllocator allocator(4096);
    auto base = get_base(allocator);
    auto first = allocator.allocate(7, 1);
    auto second = allocator.allocate(21, 64);
    auto third = allocator.allocate(31, 128);
    auto used = allocator.size();

    for (int i = 0; i < 64; ++i) {
        allocator.reset();
        check_state(allocator, 0, 4096);
        REQUIRE(allocator.allocate(7, 1) == first);
        REQUIRE(allocator.allocate(21, 64) == second);
        REQUIRE(allocator.allocate(31, 128) == third);
        REQUIRE(first == base);
        check_state(allocator, used, 4096);
    }
}

TEST_CASE("ArenaAllocator move construction preserves allocations", "[arena_allocator]") {
    ArenaAllocator source(1024);
    auto base = get_base(source);
    auto raw = static_cast<std::byte*>(source.allocate(13, 1));
    std::fill_n(raw, 13, std::byte{0x3C});
    int alive = 0;
    int destroyed = 0;
    auto ptr = source.construct<Tracked>(alive, destroyed, 42);
    auto used = source.size();
    ArenaAllocator target(std::move(source));

    check_state(target, used, 1024);
    REQUIRE(alive == 1);
    REQUIRE(ptr->value == 42);
    REQUIRE(std::all_of(raw, raw + 13, [](std::byte value) { return value == std::byte{0x3C}; }));
    REQUIRE(target.allocate(1, 1) == base + used);
    target.destruct(ptr);
    REQUIRE(alive == 0);
    REQUIRE(destroyed == 1);
}

TEST_CASE("ArenaAllocator move assignment replaces previous storage", "[arena_allocator]") {
    ArenaAllocator source(1024);
    ArenaAllocator target(128);
    int alive = 0;
    int destroyed = 0;
    auto old = target.construct<Tracked>(alive, destroyed, 1);
    target.destruct(old);
    auto base = get_base(source);
    auto ptr = source.construct<Tracked>(alive, destroyed, 2);
    auto used = source.size();

    target = std::move(source);

    check_state(target, used, 1024);
    REQUIRE(alive == 1);
    REQUIRE(destroyed == 1);
    REQUIRE(ptr->value == 2);
    REQUIRE(target.allocate(1, 1) == base + used);
    target.destruct(ptr);
    REQUIRE(alive == 0);
    REQUIRE(destroyed == 2);
}

TEST_CASE("ArenaAllocator move of empty storage", "[arena_allocator]") {
    ArenaAllocator source;
    ArenaAllocator target(std::move(source));
    check_state(target, 0, 0);
    ArenaAllocator occupied(128);
    occupied.allocate(128, 1);
    occupied = std::move(target);
    check_state(occupied, 0, 0);
    REQUIRE_THROWS_AS(occupied.allocate(1, 1), const char*);
}

TEST_CASE("ArenaAllocator self move assignment", "[arena_allocator]") {
    ArenaAllocator allocator(128);
    auto ptr = allocator.construct<uint64_t>(42);
    auto used = allocator.size();
    auto& alias = allocator;

    allocator = std::move(alias);

    check_state(allocator, used, 128);
    REQUIRE(*ptr == 42);
    allocator.destruct(ptr);
}

TEST_CASE("ArenaAllocator independent instances", "[arena_allocator]") {
    ArenaAllocator first(128);
    ArenaAllocator second(256);
    auto p1 = static_cast<std::byte*>(first.allocate(128, 1));
    auto p2 = static_cast<std::byte*>(second.allocate(256, 1));
    REQUIRE(p1 != p2);
    std::fill_n(p1, 128, std::byte{0x11});
    std::fill_n(p2, 256, std::byte{0x22});
    first.reset();
    REQUIRE(first.allocate(128, 1) == p1);
    std::fill_n(p1, 128, std::byte{0x33});
    REQUIRE(std::all_of(p2, p2 + 256, [](std::byte value) { return value == std::byte{0x22}; }));
    check_state(first, 128, 128);
    check_state(second, 256, 256);
}

TEST_CASE("ArenaAllocator randomized reference model", "[arena_allocator][stress]") {
    constexpr size_t capacity = 65536;
    ArenaAllocator allocator(capacity);
    auto base = get_base(allocator);
    std::mt19937_64 random(0xA2E4A110CA70ULL);
    std::vector<Allocation> allocations;
    allocations.reserve(512);
    std::vector<std::byte> expected_memory(capacity);

    for (size_t cycle = 0; cycle < 128; ++cycle) {
        allocator.reset();
        allocations.clear();
        size_t offset = 0;
        auto storage = static_cast<std::byte*>(allocator.allocate(capacity, 1));
        REQUIRE(storage == base);
        std::fill_n(storage, capacity, std::byte{0xEE});
        allocator.reset();
        std::fill(expected_memory.begin(), expected_memory.end(), std::byte{0xEE});

        for (size_t operation = 0; operation < 512; ++operation) {
            size_t size = 1 + random() % 513;
            size_t alignment = size_t{1} << (random() % 12);
            size_t expected = reference_offset(base, capacity, offset, size, alignment);

            if (expected > capacity) {
                REQUIRE_THROWS_AS(allocator.allocate(size, alignment), const char*);
            }
            else {
                auto ptr = static_cast<std::byte*>(allocator.allocate(size, alignment));
                REQUIRE(ptr == base + expected);
                REQUIRE(reinterpret_cast<uintptr_t>(ptr) % alignment == 0);
                REQUIRE(expected >= offset);
                REQUIRE(size <= capacity - expected);
                auto pattern = std::byte{static_cast<unsigned char>(random() % 255)};
                std::fill_n(ptr, size, pattern);
                std::fill_n(expected_memory.begin() + expected, size, pattern);
                allocations.push_back({ptr, size, pattern});
                offset = expected + size;

                if (operation % 7 == 0)
                    allocator.deallocate(ptr);
            }

            check_state(allocator, offset, capacity);
        }

        for (const auto& allocation : allocations)
            REQUIRE(std::all_of(allocation.ptr, allocation.ptr + allocation.size, [&](std::byte value) { return value == allocation.pattern; }));

        REQUIRE(std::equal(expected_memory.begin(), expected_memory.end(), base));
    }
}

TEST_CASE("ArenaAllocator large sequential mixed allocations", "[arena_allocator][stress]") {
    constexpr size_t capacity = 4 * 1024 * 1024;
    ArenaAllocator allocator(capacity);
    auto base = get_base(allocator);
    std::vector<uint64_t*> pointers;
    pointers.reserve(65536);
    size_t offset = 0;

    for (uint64_t i = 0; i < 65536; ++i) {
        size_t raw_size = 1 + i % 23;
        REQUIRE(allocator.allocate(raw_size, 1) == base + offset);
        offset += raw_size;
        size_t expected = reference_offset(base, capacity, offset, sizeof(uint64_t), alignof(uint64_t));
        REQUIRE(expected <= capacity - sizeof(uint64_t));
        auto ptr = allocator.construct<uint64_t>(i ^ 0xFEDCBA9876543210ULL);
        REQUIRE(static_cast<void*>(ptr) == base + expected);
        pointers.push_back(ptr);
        offset = expected + sizeof(uint64_t);
    }

    check_state(allocator, offset, capacity);

    for (size_t i = 0; i < pointers.size(); ++i) {
        REQUIRE(*pointers[i] == (i ^ 0xFEDCBA9876543210ULL));
        allocator.destruct(pointers[i]);
    }

    check_state(allocator, offset, capacity);
    allocator.reset();
    check_state(allocator, 0, capacity);
}
