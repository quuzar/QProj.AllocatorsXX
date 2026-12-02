#include <catch2/catch_test_macros.hpp>
#include <allocators/LinearAllocator.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

using QProj::Allocator::LinearAllocator;

namespace {
    struct Tracked {
        int* alive{};
        int value{};

        Tracked(int& counter, int value) {
            alive = &counter;
            this->value = value;
            ++*alive;
        }

        ~Tracked() {
            --*alive;
        }
    };

    struct Throwing {
        int value;

        explicit Throwing(int value) {
            if (value < 0)
                throw std::runtime_error("Construction failed");

            this->value = value;
        }
    };

    struct alignas(alignof(std::max_align_t)) Aligned {
        uint64_t value;
    };
}

TEST_CASE("LinearAllocator object semantics", "[linear_allocator]") {
    STATIC_REQUIRE(std::is_default_constructible_v<LinearAllocator<int>>);
    STATIC_REQUIRE_FALSE(std::is_copy_constructible_v<LinearAllocator<int>>);
    STATIC_REQUIRE_FALSE(std::is_copy_assignable_v<LinearAllocator<int>>);
    STATIC_REQUIRE(std::is_nothrow_move_constructible_v<LinearAllocator<int>>);
    STATIC_REQUIRE(std::is_nothrow_move_assignable_v<LinearAllocator<int>>);
}

TEST_CASE("LinearAllocator default construction", "[linear_allocator]") {
    LinearAllocator<int> allocator;

    REQUIRE(allocator.size() == 0);
    REQUIRE(allocator.capacity() == 0);
    REQUIRE(allocator.remaining() == 0);
    REQUIRE_THROWS_AS(allocator.allocate(), const char*);
    REQUIRE(allocator.size() == 0);
    REQUIRE(allocator.remaining() == 0);
}

TEST_CASE("LinearAllocator zero capacity", "[linear_allocator]") {
    REQUIRE_THROWS_AS(LinearAllocator<int>(0), const char*);
}

TEST_CASE("LinearAllocator allocation size overflow", "[linear_allocator]") {
    const uint64_t count = SIZE_MAX / sizeof(uint64_t) + 1;

    REQUIRE_THROWS_AS(LinearAllocator<uint64_t>(count), const char*);
}

TEST_CASE("LinearAllocator initial capacity", "[linear_allocator]") {
    for (uint64_t count : {1, 2, 3, 16, 64, 1024}) {
        LinearAllocator<int> allocator(count);

        REQUIRE(allocator.size() == 0);
        REQUIRE(allocator.capacity() == count);
        REQUIRE(allocator.remaining() == count);
    }
}

TEST_CASE("LinearAllocator sequential allocation", "[linear_allocator]") {
    LinearAllocator<uint64_t> allocator(128);
    uintptr_t previous{};

    for (uint64_t i = 0; i < allocator.capacity(); ++i) {
        auto ptr = allocator.allocate();
        const auto address = reinterpret_cast<uintptr_t>(ptr);

        REQUIRE(ptr != nullptr);
        REQUIRE(address % alignof(uint64_t) == 0);

        if (i != 0)
            REQUIRE(address - previous == sizeof(uint64_t));

        previous = address;

        REQUIRE(allocator.size() == i + 1);
        REQUIRE(allocator.remaining() == allocator.capacity() - i - 1);
    }
}

TEST_CASE("LinearAllocator full capacity and repeated overflow", "[linear_allocator]") {
    LinearAllocator<int> allocator(3);

    for (int i = 0; i < 3; ++i)
        REQUIRE(allocator.allocate() != nullptr);

    for (int i = 0; i < 32; ++i) {
        REQUIRE_THROWS_AS(allocator.allocate(), const char*);
        REQUIRE(allocator.size() == 3);
        REQUIRE(allocator.capacity() == 3);
        REQUIRE(allocator.remaining() == 0);
    }
}

TEST_CASE("LinearAllocator single slot capacity", "[linear_allocator]") {
    LinearAllocator<int> allocator(1);
    auto ptr = allocator.construct(42);

    REQUIRE(*ptr == 42);
    REQUIRE_THROWS_AS(allocator.construct(43), const char*);
    REQUIRE(*ptr == 42);
    REQUIRE(allocator.size() == 1);
    REQUIRE(allocator.remaining() == 0);

    allocator.destruct(ptr);
}

TEST_CASE("LinearAllocator deallocation does not reclaim slots", "[linear_allocator]") {
    LinearAllocator<int> allocator(2);
    auto first = allocator.allocate();

    allocator.deallocate(first);

    REQUIRE(allocator.size() == 1);
    REQUIRE(allocator.remaining() == 1);

    auto second = allocator.allocate();

    REQUIRE(first != second);

    allocator.deallocate(second);

    REQUIRE(allocator.size() == 2);
    REQUIRE(allocator.remaining() == 0);
    REQUIRE_THROWS_AS(allocator.allocate(), const char*);
}

TEST_CASE("LinearAllocator external object construction", "[linear_allocator]") {
    LinearAllocator<Tracked> allocator(2);
    int alive = 0;

    auto raw = allocator.allocate();

    REQUIRE(alive == 0);
    REQUIRE(allocator.size() == 1);

    auto ptr = std::construct_at(raw, alive, 73);

    REQUIRE(alive == 1);
    REQUIRE(ptr->value == 73);

    std::destroy_at(ptr);
    allocator.deallocate(raw);

    REQUIRE(alive == 0);
    REQUIRE(allocator.size() == 1);
}

TEST_CASE("LinearAllocator object construction and destruction", "[linear_allocator]") {
    LinearAllocator<Tracked> allocator(4);
    int alive = 0;

    auto first = allocator.construct(alive, 10);
    auto second = allocator.construct(alive, 20);
    auto third = allocator.construct(alive, 30);

    REQUIRE(alive == 3);
    REQUIRE(first->value == 10);
    REQUIRE(second->value == 20);
    REQUIRE(third->value == 30);

    allocator.destruct(second);

    REQUIRE(alive == 2);
    REQUIRE(allocator.size() == 3);
    REQUIRE(allocator.remaining() == 1);
    REQUIRE(first->value == 10);
    REQUIRE(third->value == 30);

    allocator.destruct(third);
    allocator.destruct(first);

    REQUIRE(alive == 0);
    REQUIRE(allocator.size() == 3);
}

TEST_CASE("LinearAllocator perfect forwarding", "[linear_allocator]") {
    LinearAllocator<std::unique_ptr<int>> allocator(1);
    auto value = std::make_unique<int>(97);
    auto original = value.get();
    auto ptr = allocator.construct(std::move(value));

    REQUIRE(value == nullptr);
    REQUIRE(ptr->get() == original);
    REQUIRE(**ptr == 97);

    allocator.destruct(ptr);
}

TEST_CASE("LinearAllocator construction exception rollback", "[linear_allocator]") {
    LinearAllocator<Throwing> allocator(2);

    REQUIRE_THROWS_AS(allocator.construct(-1), std::runtime_error);
    REQUIRE(allocator.size() == 0);
    REQUIRE(allocator.remaining() == 2);

    auto first = allocator.construct(17);

    for (int i = 0; i < 16; ++i) {
        REQUIRE_THROWS_AS(allocator.construct(-1), std::runtime_error);
        REQUIRE(allocator.size() == 1);
        REQUIRE(allocator.remaining() == 1);
        REQUIRE(first->value == 17);
    }

    auto second = allocator.construct(29);

    REQUIRE(reinterpret_cast<uintptr_t>(second) - reinterpret_cast<uintptr_t>(first) == sizeof(Throwing));
    REQUIRE(second->value == 29);
    REQUIRE(allocator.remaining() == 0);

    allocator.destruct(second);
    allocator.destruct(first);
}

TEST_CASE("LinearAllocator fundamental alignment", "[linear_allocator]") {
    LinearAllocator<Aligned> allocator(32);

    for (uint64_t i = 0; i < allocator.capacity(); ++i) {
        auto ptr = allocator.construct(Aligned{i});

        REQUIRE(reinterpret_cast<uintptr_t>(ptr) % alignof(Aligned) == 0);
        REQUIRE(ptr->value == i);

        allocator.destruct(ptr);
    }
}

TEST_CASE("LinearAllocator reset reuses storage", "[linear_allocator]") {
    LinearAllocator<int> allocator(4);
    std::array<int*, 4> addresses{};

    for (size_t i = 0; i < addresses.size(); ++i)
        addresses[i] = allocator.allocate();

    REQUIRE_THROWS_AS(allocator.allocate(), const char*);

    for (int cycle = 0; cycle < 16; ++cycle) {
        allocator.reset();

        REQUIRE(allocator.size() == 0);
        REQUIRE(allocator.capacity() == 4);
        REQUIRE(allocator.remaining() == 4);

        for (auto address : addresses)
            REQUIRE(allocator.allocate() == address);
    }
}

TEST_CASE("LinearAllocator reset after explicit destruction", "[linear_allocator]") {
    LinearAllocator<Tracked> allocator(1);
    int alive = 0;

    auto first = allocator.construct(alive, 12);
    const auto address = reinterpret_cast<uintptr_t>(first);
    allocator.destruct(first);
    allocator.reset();

    REQUIRE(alive == 0);
    REQUIRE(allocator.size() == 0);

    auto second = allocator.construct(alive, 34);

    REQUIRE(reinterpret_cast<uintptr_t>(second) == address);
    REQUIRE(second->value == 34);
    REQUIRE(alive == 1);

    allocator.destruct(second);

    REQUIRE(alive == 0);
}

TEST_CASE("LinearAllocator reset on empty allocator", "[linear_allocator]") {
    LinearAllocator<int> allocator;

    allocator.reset();
    allocator.reset();

    REQUIRE(allocator.size() == 0);
    REQUIRE(allocator.capacity() == 0);
    REQUIRE(allocator.remaining() == 0);
    REQUIRE_THROWS_AS(allocator.allocate(), const char*);
}

TEST_CASE("LinearAllocator move construction", "[linear_allocator]") {
    LinearAllocator<int> source(4);
    auto first = source.construct(11);
    auto second = source.construct(22);

    LinearAllocator<int> target(std::move(source));

    REQUIRE(target.size() == 2);
    REQUIRE(target.capacity() == 4);
    REQUIRE(target.remaining() == 2);
    REQUIRE(*first == 11);
    REQUIRE(*second == 22);

    auto third = target.construct(33);

    REQUIRE(reinterpret_cast<uintptr_t>(third) - reinterpret_cast<uintptr_t>(second) == sizeof(int));
    REQUIRE(*third == 33);

    target.destruct(third);
    target.destruct(second);
    target.destruct(first);
}

TEST_CASE("LinearAllocator move assignment", "[linear_allocator]") {
    LinearAllocator<Tracked> source(4);
    LinearAllocator<Tracked> target(2);
    int alive = 0;

    auto old = target.construct(alive, 90);
    target.destruct(old);

    auto first = source.construct(alive, 10);
    auto second = source.construct(alive, 20);

    target = std::move(source);

    REQUIRE(target.size() == 2);
    REQUIRE(target.capacity() == 4);
    REQUIRE(target.remaining() == 2);
    REQUIRE(alive == 2);
    REQUIRE(first->value == 10);
    REQUIRE(second->value == 20);

    auto third = target.construct(alive, 30);

    REQUIRE(third->value == 30);
    REQUIRE(alive == 3);

    target.destruct(third);
    target.destruct(second);
    target.destruct(first);

    REQUIRE(alive == 0);
}

TEST_CASE("LinearAllocator self move assignment", "[linear_allocator]") {
    LinearAllocator<int> allocator(2);
    auto ptr = allocator.construct(56);
    auto& alias = allocator;

    allocator = std::move(alias);

    REQUIRE(allocator.size() == 1);
    REQUIRE(allocator.capacity() == 2);
    REQUIRE(allocator.remaining() == 1);
    REQUIRE(*ptr == 56);

    allocator.destruct(ptr);
}

TEST_CASE("LinearAllocator independent instances", "[linear_allocator]") {
    LinearAllocator<int> first(2);
    LinearAllocator<int> second(3);
    auto a = first.construct(10);
    auto b = second.construct(20);

    REQUIRE(a != b);
    REQUIRE(*a == 10);
    REQUIRE(*b == 20);

    first.destruct(a);
    first.reset();

    REQUIRE(first.size() == 0);
    REQUIRE(second.size() == 1);
    REQUIRE(second.remaining() == 2);
    REQUIRE(*b == 20);

    second.destruct(b);
}

TEST_CASE("LinearAllocator large capacity", "[linear_allocator]") {
    constexpr uint64_t count = 65536;
    LinearAllocator<uint64_t> allocator(count);
    std::vector<uint64_t*> pointers(count);

    for (uint64_t i = 0; i < count; ++i)
        pointers[i] = allocator.construct(i);

    REQUIRE(allocator.size() == count);
    REQUIRE(allocator.remaining() == 0);
    REQUIRE_THROWS_AS(allocator.allocate(), const char*);

    for (uint64_t i = 0; i < count; ++i) {
        REQUIRE(*pointers[i] == i);
        allocator.destruct(pointers[i]);
    }
}
