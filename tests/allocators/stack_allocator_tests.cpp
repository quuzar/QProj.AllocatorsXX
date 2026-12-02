#include <catch2/catch_test_macros.hpp>
#include <allocators/StackAllocator.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

using QProj::Allocator::StackAllocator;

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

TEST_CASE("StackAllocator object semantics", "[stack_allocator]") {
    STATIC_REQUIRE(std::is_default_constructible_v<StackAllocator<int>>);
    STATIC_REQUIRE_FALSE(std::is_copy_constructible_v<StackAllocator<int>>);
    STATIC_REQUIRE_FALSE(std::is_copy_assignable_v<StackAllocator<int>>);
    STATIC_REQUIRE(std::is_nothrow_move_constructible_v<StackAllocator<int>>);
    STATIC_REQUIRE(std::is_nothrow_move_assignable_v<StackAllocator<int>>);
}

TEST_CASE("StackAllocator default construction", "[stack_allocator]") {
    StackAllocator<int> allocator;

    REQUIRE(allocator.size() == 0);
    REQUIRE(allocator.capacity() == 0);
    REQUIRE(allocator.remaining() == 0);
    REQUIRE_THROWS_AS(allocator.allocate(), const char*);
    REQUIRE(allocator.size() == 0);
    REQUIRE(allocator.remaining() == 0);
    REQUIRE_THROWS_AS(allocator.deallocate(), const char*);
    REQUIRE_THROWS_AS(allocator.destruct(nullptr), const char*);
}

TEST_CASE("StackAllocator zero capacity", "[stack_allocator]") {
    REQUIRE_THROWS_AS(StackAllocator<int>(0), const char*);
}

TEST_CASE("StackAllocator allocation size overflow", "[stack_allocator]") {
    const uint64_t count = SIZE_MAX / sizeof(uint64_t) + 1;

    REQUIRE_THROWS_AS(StackAllocator<uint64_t>(count), const char*);
}

TEST_CASE("StackAllocator initial capacity", "[stack_allocator]") {
    for (uint64_t count : {1, 2, 3, 16, 64, 1024}) {
        StackAllocator<int> allocator(count);

        REQUIRE(allocator.size() == 0);
        REQUIRE(allocator.capacity() == count);
        REQUIRE(allocator.remaining() == count);
    }
}

TEST_CASE("StackAllocator sequential allocation", "[stack_allocator]") {
    StackAllocator<uint64_t> allocator(128);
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

TEST_CASE("StackAllocator full capacity and repeated overflow", "[stack_allocator]") {
    StackAllocator<int> allocator(3);

    for (int i = 0; i < 3; ++i)
        REQUIRE(allocator.allocate() != nullptr);

    for (int i = 0; i < 32; ++i) {
        REQUIRE_THROWS_AS(allocator.allocate(), const char*);
        REQUIRE(allocator.size() == 3);
        REQUIRE(allocator.capacity() == 3);
        REQUIRE(allocator.remaining() == 0);
    }
}

TEST_CASE("StackAllocator single slot capacity", "[stack_allocator]") {
    StackAllocator<int> allocator(1);
    auto ptr = allocator.construct(42);

    REQUIRE(*ptr == 42);
    REQUIRE_THROWS_AS(allocator.construct(43), const char*);
    REQUIRE(*ptr == 42);
    REQUIRE(allocator.size() == 1);
    REQUIRE(allocator.remaining() == 0);

    allocator.destruct(ptr);
}

TEST_CASE("StackAllocator deallocation reclaims last slot", "[stack_allocator]") {
    StackAllocator<int> allocator(3);
    auto first = allocator.allocate();
    auto second = allocator.allocate();
    auto third = allocator.allocate();

    allocator.deallocate();

    REQUIRE(allocator.size() == 2);
    REQUIRE(allocator.remaining() == 1);
    REQUIRE(allocator.allocate() == third);

    allocator.deallocate();
    allocator.deallocate();

    REQUIRE(allocator.size() == 1);
    REQUIRE(allocator.allocate() == second);
    REQUIRE(allocator.allocate() == third);

    allocator.deallocate();
    allocator.deallocate();
    allocator.deallocate();

    REQUIRE(allocator.size() == 0);
    REQUIRE(allocator.remaining() == 3);
    REQUIRE(allocator.allocate() == first);
    allocator.deallocate();
}

TEST_CASE("StackAllocator external object construction", "[stack_allocator]") {
    StackAllocator<Tracked> allocator(2);
    int alive = 0;

    auto raw = allocator.allocate();

    REQUIRE(alive == 0);
    REQUIRE(allocator.size() == 1);

    auto ptr = std::construct_at(raw, alive, 73);

    REQUIRE(alive == 1);
    REQUIRE(ptr->value == 73);

    std::destroy_at(ptr);
    allocator.deallocate();

    REQUIRE(alive == 0);
    REQUIRE(allocator.size() == 0);
}

TEST_CASE("StackAllocator object construction and destruction", "[stack_allocator]") {
    StackAllocator<Tracked> allocator(4);
    int alive = 0;

    auto first = allocator.construct(alive, 10);
    auto second = allocator.construct(alive, 20);
    auto third = allocator.construct(alive, 30);

    REQUIRE(alive == 3);
    REQUIRE(first->value == 10);
    REQUIRE(second->value == 20);
    REQUIRE(third->value == 30);

    allocator.destruct(third);

    REQUIRE(alive == 2);
    REQUIRE(allocator.size() == 2);
    REQUIRE(allocator.remaining() == 2);
    REQUIRE(first->value == 10);
    REQUIRE(second->value == 20);

    auto replacement = allocator.construct(alive, 40);

    REQUIRE(replacement == third);
    REQUIRE(replacement->value == 40);
    REQUIRE(alive == 3);

    allocator.destruct(replacement);
    allocator.destruct(second);
    allocator.destruct(first);

    REQUIRE(alive == 0);
    REQUIRE(allocator.size() == 0);
    REQUIRE(allocator.remaining() == 4);
}

TEST_CASE("StackAllocator perfect forwarding", "[stack_allocator]") {
    StackAllocator<std::unique_ptr<int>> allocator(1);
    auto value = std::make_unique<int>(97);
    auto original = value.get();
    auto ptr = allocator.construct(std::move(value));

    REQUIRE(value == nullptr);
    REQUIRE(ptr->get() == original);
    REQUIRE(**ptr == 97);

    allocator.destruct(ptr);
}

TEST_CASE("StackAllocator construction exception rollback", "[stack_allocator]") {
    StackAllocator<Throwing> allocator(2);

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

TEST_CASE("StackAllocator fundamental alignment", "[stack_allocator]") {
    StackAllocator<Aligned> allocator(32);
    std::array<Aligned*, 32> pointers{};

    for (uint64_t i = 0; i < allocator.capacity(); ++i) {
        auto ptr = allocator.construct(Aligned{i});
        pointers[i] = ptr;

        REQUIRE(reinterpret_cast<uintptr_t>(ptr) % alignof(Aligned) == 0);
        REQUIRE(ptr->value == i);
    }

    for (size_t i = pointers.size(); i != 0; --i)
        allocator.destruct(pointers[i - 1]);

    REQUIRE(allocator.size() == 0);
}

TEST_CASE("StackAllocator reset reuses storage", "[stack_allocator]") {
    StackAllocator<int> allocator(4);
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

TEST_CASE("StackAllocator reset after explicit destruction", "[stack_allocator]") {
    StackAllocator<Tracked> allocator(1);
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

TEST_CASE("StackAllocator reset on empty allocator", "[stack_allocator]") {
    StackAllocator<int> allocator;

    allocator.reset();
    allocator.reset();

    REQUIRE(allocator.size() == 0);
    REQUIRE(allocator.capacity() == 0);
    REQUIRE(allocator.remaining() == 0);
    REQUIRE_THROWS_AS(allocator.allocate(), const char*);
}

TEST_CASE("StackAllocator move construction", "[stack_allocator]") {
    StackAllocator<int> source(4);
    auto first = source.construct(11);
    auto second = source.construct(22);

    StackAllocator<int> target(std::move(source));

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

TEST_CASE("StackAllocator move assignment", "[stack_allocator]") {
    StackAllocator<Tracked> source(4);
    StackAllocator<Tracked> target(2);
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

TEST_CASE("StackAllocator self move assignment", "[stack_allocator]") {
    StackAllocator<int> allocator(2);
    auto ptr = allocator.construct(56);
    auto& alias = allocator;

    allocator = std::move(alias);

    REQUIRE(allocator.size() == 1);
    REQUIRE(allocator.capacity() == 2);
    REQUIRE(allocator.remaining() == 1);
    REQUIRE(*ptr == 56);

    allocator.destruct(ptr);
}

TEST_CASE("StackAllocator independent instances", "[stack_allocator]") {
    StackAllocator<int> first(2);
    StackAllocator<int> second(3);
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

TEST_CASE("StackAllocator large capacity", "[stack_allocator]") {
    constexpr uint64_t count = 65536;
    StackAllocator<uint64_t> allocator(count);
    std::vector<uint64_t*> pointers(count);

    for (uint64_t i = 0; i < count; ++i)
        pointers[i] = allocator.construct(i);

    REQUIRE(allocator.size() == count);
    REQUIRE(allocator.remaining() == 0);
    REQUIRE_THROWS_AS(allocator.allocate(), const char*);

    for (uint64_t i = count; i != 0; --i) {
        REQUIRE(*pointers[i - 1] == i - 1);
        allocator.destruct(pointers[i - 1]);
        REQUIRE(allocator.size() == i - 1);
        REQUIRE(allocator.remaining() == count - i + 1);
    }

    REQUIRE_THROWS_AS(allocator.deallocate(), const char*);
    REQUIRE(allocator.allocate() == pointers.front());
    allocator.deallocate();
}

TEST_CASE("StackAllocator repeated underflow preserves state", "[stack_allocator]") {
    StackAllocator<int> allocator(2);

    for (int i = 0; i < 32; ++i) {
        REQUIRE_THROWS_AS(allocator.deallocate(), const char*);
        REQUIRE_THROWS_AS(allocator.destruct(nullptr), const char*);
        REQUIRE(allocator.size() == 0);
        REQUIRE(allocator.capacity() == 2);
        REQUIRE(allocator.remaining() == 2);
    }

    auto ptr = allocator.construct(42);
    REQUIRE(*ptr == 42);
    allocator.destruct(ptr);
}

TEST_CASE("StackAllocator rejects non LIFO destruction", "[stack_allocator]") {
    StackAllocator<Tracked> allocator(3);
    int alive = 0;
    auto first = allocator.construct(alive, 10);
    auto second = allocator.construct(alive, 20);
    auto third = allocator.construct(alive, 30);

    REQUIRE_THROWS_AS(allocator.destruct(first), const char*);
    REQUIRE_THROWS_AS(allocator.destruct(second), const char*);
    REQUIRE(allocator.size() == 3);
    REQUIRE(allocator.remaining() == 0);
    REQUIRE(alive == 3);
    REQUIRE(first->value == 10);
    REQUIRE(second->value == 20);
    REQUIRE(third->value == 30);

    allocator.destruct(third);
    REQUIRE_THROWS_AS(allocator.destruct(first), const char*);
    REQUIRE(allocator.size() == 2);
    REQUIRE(alive == 2);

    allocator.destruct(second);
    allocator.destruct(first);
    REQUIRE(alive == 0);
}

TEST_CASE("StackAllocator rejects foreign and null pointers", "[stack_allocator]") {
    StackAllocator<Tracked> allocator(2);
    StackAllocator<Tracked> other(1);
    int alive = 0;
    auto ptr = allocator.construct(alive, 10);
    auto foreign = other.construct(alive, 20);

    REQUIRE_THROWS_AS(allocator.destruct(nullptr), const char*);
    REQUIRE_THROWS_AS(allocator.destruct(foreign), const char*);
    REQUIRE(allocator.size() == 1);
    REQUIRE(allocator.remaining() == 1);
    REQUIRE(other.size() == 1);
    REQUIRE(alive == 2);
    REQUIRE(ptr->value == 10);
    REQUIRE(foreign->value == 20);

    other.destruct(foreign);
    allocator.destruct(ptr);
    REQUIRE(alive == 0);
}

TEST_CASE("StackAllocator repeated fill and drain", "[stack_allocator]") {
    StackAllocator<uint64_t> allocator(64);
    std::array<uint64_t*, 64> pointers{};

    for (uint64_t cycle = 0; cycle < 128; ++cycle) {
        for (uint64_t i = 0; i < pointers.size(); ++i) {
            auto ptr = allocator.construct(cycle * pointers.size() + i);

            if (cycle != 0)
                REQUIRE(ptr == pointers[i]);

            pointers[i] = ptr;
        }

        REQUIRE(allocator.remaining() == 0);
        REQUIRE_THROWS_AS(allocator.allocate(), const char*);

        for (size_t i = pointers.size(); i != 0; --i) {
            REQUIRE(*pointers[i - 1] == cycle * pointers.size() + i - 1);
            allocator.destruct(pointers[i - 1]);
        }

        REQUIRE(allocator.size() == 0);
        REQUIRE(allocator.remaining() == pointers.size());
    }
}

TEST_CASE("StackAllocator mixed raw and constructed slots", "[stack_allocator]") {
    StackAllocator<Tracked> allocator(3);
    int alive = 0;
    auto first = allocator.allocate();
    auto second = allocator.construct(alive, 20);
    auto third = allocator.allocate();

    REQUIRE(alive == 1);
    REQUIRE_THROWS_AS(allocator.destruct(second), const char*);
    REQUIRE(allocator.size() == 3);
    REQUIRE(alive == 1);

    allocator.deallocate();
    auto replacement = allocator.construct(alive, 30);
    REQUIRE(replacement == third);
    REQUIRE(alive == 2);

    allocator.destruct(replacement);
    allocator.destruct(second);
    REQUIRE(alive == 0);
    REQUIRE(allocator.size() == 1);

    auto ptr = std::construct_at(first, alive, 10);
    allocator.destruct(ptr);
    REQUIRE(alive == 0);
    REQUIRE(allocator.size() == 0);
}
