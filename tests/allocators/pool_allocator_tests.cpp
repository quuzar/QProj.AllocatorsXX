#include <catch2/catch_test_macros.hpp>
#include <allocators/PoolAllocator.hpp>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <stdexcept>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

using QProj::Allocator::PoolAllocator;

namespace {
    template<typename T>
    void check_state(const PoolAllocator<T>& allocator, uint64_t used, uint64_t capacity) {
        REQUIRE(allocator.size() == used);
        REQUIRE(allocator.capacity() == capacity);
        REQUIRE(allocator.remaining() == capacity - used);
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

    struct Throwing {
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

    struct alignas(64) Payload {
        std::array<uint64_t, 8> words{};

        explicit Payload(uint64_t seed) {
            for (size_t i = 0; i < words.size(); ++i)
                words[i] = seed ^ (UINT64_C(0x9e3779b97f4a7c15) * (i + 1));
        }
    };

    struct BytePayload {
        std::byte bytes[17]{};
    };

    template<size_t Alignment>
    struct alignas(Alignment) Aligned {
        uint64_t value{};
    };

    struct Reentrant {
        uint64_t value{};

        Reentrant(PoolAllocator<Reentrant>& allocator, Reentrant*& nested, bool fail) {
            nested = allocator.construct(42);
            if (fail)
                throw std::runtime_error("Outer construction failed");
        }

        explicit Reentrant(uint64_t value) {
            this->value = value;
        }
    };

    template<typename T>
    void check_alignment() {
        PoolAllocator<T> allocator(33);
        std::vector<T*> pointers;

        for (size_t i = 0; i < 33; ++i) {
            auto ptr = allocator.construct();
            REQUIRE(reinterpret_cast<uintptr_t>(ptr) % alignof(T) == 0);
            pointers.push_back(ptr);
        }

        for (auto ptr : pointers)
            allocator.destruct(ptr);

        check_state(allocator, 0, 33);
    }
}

TEST_CASE("PoolAllocator object semantics", "[pool_allocator]") {
    STATIC_REQUIRE(std::is_default_constructible_v<PoolAllocator<int>>);
    STATIC_REQUIRE_FALSE(std::is_copy_constructible_v<PoolAllocator<int>>);
    STATIC_REQUIRE_FALSE(std::is_copy_assignable_v<PoolAllocator<int>>);
    STATIC_REQUIRE(std::is_nothrow_move_constructible_v<PoolAllocator<int>>);
    STATIC_REQUIRE(std::is_nothrow_move_assignable_v<PoolAllocator<int>>);
    STATIC_REQUIRE(std::is_nothrow_destructible_v<PoolAllocator<int>>);
}

TEST_CASE("PoolAllocator default construction", "[pool_allocator]") {
    PoolAllocator<int> allocator;
    check_state(allocator, 0, 0);
    REQUIRE_THROWS_AS(allocator.allocate(), const char*);
    REQUIRE_THROWS_AS(allocator.construct(1), const char*);
    REQUIRE_THROWS_AS(allocator.deallocate(nullptr), const char*);
    REQUIRE_THROWS_AS(allocator.destruct(nullptr), const char*);
    allocator.reset();
    check_state(allocator, 0, 0);
}

TEST_CASE("PoolAllocator rejects zero capacity", "[pool_allocator]") {
    REQUIRE_THROWS_AS(PoolAllocator<int>(0), const char*);
}

TEST_CASE("PoolAllocator rejects storage size overflow", "[pool_allocator]") {
    REQUIRE_THROWS_AS(PoolAllocator<uint64_t>(UINT64_MAX), const char*);
    REQUIRE_THROWS_AS(PoolAllocator<Aligned<4096>>(UINT64_MAX / sizeof(Aligned<4096>) + 1), const char*);
}

TEST_CASE("PoolAllocator initial capacities", "[pool_allocator]") {
    for (uint64_t capacity : {1, 2, 3, 7, 8, 63, 64, 65, 127, 128, 129, 1024}) {
        PoolAllocator<uint64_t> allocator(capacity);
        check_state(allocator, 0, capacity);
    }
}

TEST_CASE("PoolAllocator single slot reuse", "[pool_allocator]") {
    PoolAllocator<int> allocator(1);
    auto first = allocator.allocate();

    for (int i = 0; i < 1024; ++i) {
        check_state(allocator, 1, 1);
        REQUIRE_THROWS_AS(allocator.allocate(), const char*);
        allocator.deallocate(first);
        check_state(allocator, 0, 1);
        REQUIRE(allocator.allocate() == first);
    }

    allocator.deallocate(first);
    check_state(allocator, 0, 1);
}

TEST_CASE("PoolAllocator full capacity and unique addresses", "[pool_allocator]") {
    PoolAllocator<uint64_t> allocator(257);
    std::unordered_set<uint64_t*> addresses;

    for (uint64_t i = 0; i < 257; ++i) {
        auto ptr = allocator.allocate();
        REQUIRE(ptr != nullptr);
        REQUIRE(addresses.insert(ptr).second);
        check_state(allocator, i + 1, 257);
    }

    for (auto ptr : addresses)
        allocator.deallocate(ptr);

    check_state(allocator, 0, 257);
}

TEST_CASE("PoolAllocator repeated exhaustion preserves state", "[pool_allocator]") {
    PoolAllocator<int> allocator(3);
    auto a = allocator.construct(10);
    auto b = allocator.construct(20);
    auto c = allocator.construct(30);

    for (int i = 0; i < 64; ++i) {
        REQUIRE_THROWS_AS(allocator.allocate(), const char*);
        REQUIRE_THROWS_AS(allocator.construct(99), const char*);
        check_state(allocator, 3, 3);
        REQUIRE(*a == 10);
        REQUIRE(*b == 20);
        REQUIRE(*c == 30);
    }

    allocator.destruct(b);
    auto next = allocator.construct(40);
    REQUIRE(next == b);
    REQUIRE(*next == 40);
    allocator.destruct(c);
    allocator.destruct(a);
    allocator.destruct(next);
    check_state(allocator, 0, 3);
}

TEST_CASE("PoolAllocator arbitrary release order", "[pool_allocator]") {
    PoolAllocator<int> allocator(8);
    std::array<int*, 8> pointers{};

    for (size_t i = 0; i < pointers.size(); ++i)
        pointers[i] = allocator.construct(static_cast<int>(i));

    for (size_t i : {3, 0, 6, 2})
        allocator.destruct(pointers[i]);

    check_state(allocator, 4, 8);
    for (size_t i : {1, 4, 5, 7})
        REQUIRE(*pointers[i] == static_cast<int>(i));

    for (size_t i : {2, 6, 0, 3}) {
        auto ptr = allocator.construct(static_cast<int>(i + 100));
        REQUIRE(ptr == pointers[i]);
        pointers[i] = ptr;
    }

    check_state(allocator, 8, 8);
    for (auto ptr : pointers)
        allocator.destruct(ptr);
    check_state(allocator, 0, 8);
}

TEST_CASE("PoolAllocator free list joins released and unused slots", "[pool_allocator]") {
    PoolAllocator<int> allocator(6);
    auto a = allocator.allocate();
    auto b = allocator.allocate();
    auto c = allocator.allocate();
    allocator.deallocate(b);
    allocator.deallocate(a);

    REQUIRE(allocator.allocate() == a);
    REQUIRE(allocator.allocate() == b);
    std::unordered_set<int*> addresses{a, b, c};

    for (int i = 0; i < 3; ++i)
        REQUIRE(addresses.insert(allocator.allocate()).second);

    check_state(allocator, 6, 6);
    for (auto ptr : addresses)
        allocator.deallocate(ptr);
    check_state(allocator, 0, 6);
}

TEST_CASE("PoolAllocator rejects deallocation from empty pool", "[pool_allocator]") {
    PoolAllocator<int> allocator(4);
    int foreign = 0;
    REQUIRE_THROWS_AS(allocator.deallocate(&foreign), const char*);
    REQUIRE_THROWS_AS(allocator.deallocate(nullptr), const char*);
    auto ptr = allocator.allocate();
    allocator.deallocate(ptr);
    REQUIRE_THROWS_AS(allocator.deallocate(ptr), const char*);
    check_state(allocator, 0, 4);
}

TEST_CASE("PoolAllocator rejects double free with other occupied slots", "[pool_allocator]") {
    PoolAllocator<int> allocator(4);
    auto a = allocator.allocate();
    auto b = allocator.construct(20);
    auto c = allocator.allocate();
    allocator.deallocate(a);

    for (int i = 0; i < 32; ++i) {
        REQUIRE_THROWS_AS(allocator.deallocate(a), const char*);
        check_state(allocator, 2, 4);
        REQUIRE(*b == 20);
    }

    REQUIRE(allocator.allocate() == a);
    auto d = allocator.allocate();
    REQUIRE(d != a);
    REQUIRE(d != b);
    REQUIRE(d != c);
    check_state(allocator, 4, 4);
    allocator.deallocate(d);
    allocator.deallocate(c);
    allocator.destruct(b);
    allocator.deallocate(a);
}

TEST_CASE("PoolAllocator rejects null and foreign pointers", "[pool_allocator]") {
    PoolAllocator<int> allocator(3);
    PoolAllocator<int> other(2);
    auto a = allocator.construct(10);
    auto b = other.construct(20);
    int local = 30;

    REQUIRE_THROWS_AS(allocator.deallocate(nullptr), const char*);
    REQUIRE_THROWS_AS(allocator.deallocate(b), const char*);
    REQUIRE_THROWS_AS(allocator.deallocate(&local), const char*);
    check_state(allocator, 1, 3);
    check_state(other, 1, 2);
    REQUIRE(*a == 10);
    REQUIRE(*b == 20);
    REQUIRE(local == 30);
    allocator.destruct(a);
    other.destruct(b);
}

TEST_CASE("PoolAllocator rejects pointers inside a slot", "[pool_allocator]") {
    PoolAllocator<BytePayload> allocator(3);
    auto ptr = allocator.construct();
    for (size_t i = 0; i < sizeof(BytePayload); ++i)
        ptr->bytes[i] = static_cast<std::byte>(i);

    for (size_t i = 1; i < sizeof(BytePayload); ++i) {
        auto interior = reinterpret_cast<BytePayload*>(ptr->bytes + i);
        REQUIRE_THROWS_AS(allocator.deallocate(interior), const char*);
        REQUIRE_THROWS_AS(allocator.destruct(interior), const char*);
        check_state(allocator, 1, 3);
    }

    for (size_t i = 0; i < sizeof(BytePayload); ++i)
        REQUIRE(ptr->bytes[i] == static_cast<std::byte>(i));
    allocator.destruct(ptr);
}

TEST_CASE("PoolAllocator rejects never allocated slots", "[pool_allocator]") {
    PoolAllocator<int> allocator(4);
    std::array<int*, 4> pointers{};
    for (auto& ptr : pointers)
        ptr = allocator.allocate();
    allocator.reset();
    auto first = allocator.construct(7);
    REQUIRE(first == pointers[0]);

    for (size_t i = 1; i < pointers.size(); ++i) {
        REQUIRE_THROWS_AS(allocator.deallocate(pointers[i]), const char*);
        REQUIRE_THROWS_AS(allocator.destruct(pointers[i]), const char*);
        check_state(allocator, 1, 4);
    }

    REQUIRE(*first == 7);
    allocator.destruct(first);
}

TEST_CASE("PoolAllocator destruct validates before invoking destructor", "[pool_allocator]") {
    int alive = 0;
    int destroyed = 0;
    PoolAllocator<Tracked> allocator(3);
    PoolAllocator<Tracked> other(2);
    auto a = allocator.construct(alive, destroyed, 11);
    auto b = allocator.construct(alive, destroyed, 22);
    auto foreign = other.construct(alive, destroyed, 33);

    REQUIRE_THROWS_AS(allocator.destruct(nullptr), const char*);
    REQUIRE_THROWS_AS(allocator.destruct(foreign), const char*);
    REQUIRE(alive == 3);
    REQUIRE(destroyed == 0);
    allocator.destruct(a);
    REQUIRE_THROWS_AS(allocator.destruct(a), const char*);
    REQUIRE(alive == 2);
    REQUIRE(destroyed == 1);
    REQUIRE(b->value == 22);
    REQUIRE(foreign->value == 33);
    check_state(allocator, 1, 3);
    allocator.destruct(b);
    other.destruct(foreign);
    REQUIRE(alive == 0);
    REQUIRE(destroyed == 3);
}

TEST_CASE("PoolAllocator external lifetime management", "[pool_allocator]") {
    int alive = 0;
    int destroyed = 0;
    PoolAllocator<Tracked> allocator(2);
    auto raw = allocator.allocate();
    auto ptr = std::construct_at(raw, alive, destroyed, 77);
    REQUIRE(alive == 1);
    REQUIRE(ptr->value == 77);
    std::destroy_at(ptr);
    REQUIRE(alive == 0);
    REQUIRE(destroyed == 1);
    check_state(allocator, 1, 2);
    allocator.deallocate(ptr);
    check_state(allocator, 0, 2);
    auto again = allocator.construct(alive, destroyed, 88);
    REQUIRE(again == raw);
    allocator.destruct(again);
    REQUIRE(destroyed == 2);
}

TEST_CASE("PoolAllocator nontrivial objects in arbitrary order", "[pool_allocator]") {
    int alive = 0;
    int destroyed = 0;
    PoolAllocator<Tracked> allocator(16);
    std::array<Tracked*, 16> objects{};
    for (size_t i = 0; i < objects.size(); ++i)
        objects[i] = allocator.construct(alive, destroyed, i);
    REQUIRE(alive == 16);
    for (size_t i = 0; i < objects.size(); i += 2)
        allocator.destruct(objects[i]);
    REQUIRE(alive == 8);
    REQUIRE(destroyed == 8);
    for (size_t i = 1; i < objects.size(); i += 2) {
        REQUIRE(objects[i]->value == i);
        allocator.destruct(objects[i]);
    }
    REQUIRE(alive == 0);
    REQUIRE(destroyed == 16);
    check_state(allocator, 0, 16);
}

TEST_CASE("PoolAllocator perfect forwarding and move-only values", "[pool_allocator]") {
    PoolAllocator<Forwarded> allocator(2);
    int reference = 17;
    auto value = std::make_unique<int>(42);
    auto ptr = allocator.construct(std::move(value), reference);
    REQUIRE(value == nullptr);
    REQUIRE(*ptr->value == 42);
    REQUIRE(ptr->reference == &reference);
    *ptr->reference = 99;
    REQUIRE(reference == 99);
    allocator.destruct(ptr);
    check_state(allocator, 0, 2);
}

TEST_CASE("PoolAllocator value initialization on reused storage", "[pool_allocator]") {
    PoolAllocator<uint64_t> allocator(1);
    auto first = allocator.construct(UINT64_MAX);
    REQUIRE(*first == UINT64_MAX);
    allocator.destruct(first);
    auto second = allocator.construct();
    REQUIRE(first == second);
    REQUIRE(*second == 0);
    allocator.destruct(second);
}

TEST_CASE("PoolAllocator failed construction restores the free list", "[pool_allocator]") {
    PoolAllocator<Throwing> allocator(3);
    auto first = allocator.construct(false, 1);
    auto slot = allocator.allocate();
    allocator.deallocate(slot);

    for (int i = 0; i < 128; ++i) {
        REQUIRE_THROWS_AS(allocator.construct(true, 99), std::runtime_error);
        check_state(allocator, 1, 3);
        REQUIRE(first->value == 1);
    }

    auto second = allocator.construct(false, 2);
    REQUIRE(second == slot);
    auto third = allocator.construct(false, 3);
    REQUIRE(third != first);
    REQUIRE(third != second);
    check_state(allocator, 3, 3);
    allocator.destruct(second);
    allocator.destruct(first);
    allocator.destruct(third);
}

TEST_CASE("PoolAllocator failed construction in last free slot", "[pool_allocator]") {
    PoolAllocator<Throwing> allocator(1);
    auto slot = allocator.allocate();
    allocator.deallocate(slot);
    REQUIRE_THROWS_AS(allocator.construct(true, 5), std::runtime_error);
    check_state(allocator, 0, 1);
    auto ptr = allocator.construct(false, 6);
    REQUIRE(ptr == slot);
    REQUIRE(ptr->value == 6);
    allocator.destruct(ptr);
}

TEST_CASE("PoolAllocator exhaustion does not invoke constructor", "[pool_allocator]") {
    int alive = 0;
    int destroyed = 0;
    PoolAllocator<Tracked> allocator(1);
    auto ptr = allocator.construct(alive, destroyed, 1);
    REQUIRE_THROWS_AS(allocator.construct(alive, destroyed, 2), const char*);
    REQUIRE(alive == 1);
    REQUIRE(destroyed == 0);
    allocator.destruct(ptr);
    REQUIRE(alive == 0);
}

TEST_CASE("PoolAllocator reentrant construction rollback preserves nested allocation", "[pool_allocator]") {
    PoolAllocator<Reentrant> allocator(3);
    auto outer_slot = allocator.allocate();
    allocator.deallocate(outer_slot);
    Reentrant* nested = nullptr;
    REQUIRE_THROWS_AS(allocator.construct(allocator, nested, true), std::runtime_error);
    REQUIRE(nested != nullptr);
    REQUIRE(nested != outer_slot);
    REQUIRE(nested->value == 42);
    check_state(allocator, 1, 3);
    auto recovered = allocator.construct(7);
    REQUIRE(recovered == outer_slot);
    REQUIRE(nested->value == 42);
    allocator.destruct(nested);
    allocator.destruct(recovered);
    check_state(allocator, 0, 3);
}

TEST_CASE("PoolAllocator alignment for small and ordinary types", "[pool_allocator]") {
    check_alignment<uint8_t>();
    check_alignment<uint16_t>();
    check_alignment<uint32_t>();
    check_alignment<uint64_t>();
    check_alignment<std::max_align_t>();
    check_alignment<BytePayload>();
}

TEST_CASE("PoolAllocator extended alignment through 4096 bytes", "[pool_allocator]") {
    check_alignment<Aligned<32>>();
    check_alignment<Aligned<64>>();
    check_alignment<Aligned<128>>();
    check_alignment<Aligned<256>>();
    check_alignment<Aligned<512>>();
    check_alignment<Aligned<1024>>();
    check_alignment<Aligned<2048>>();
    check_alignment<Aligned<4096>>();
}

TEST_CASE("PoolAllocator reset restores every slot exactly once", "[pool_allocator]") {
    PoolAllocator<int> allocator(65);
    std::vector<int*> initial;
    for (size_t i = 0; i < 65; ++i)
        initial.push_back(allocator.allocate());
    for (size_t i = 1; i < initial.size(); i += 2)
        allocator.deallocate(initial[i]);

    for (int round = 0; round < 16; ++round) {
        allocator.reset();
        check_state(allocator, 0, 65);
        for (auto ptr : initial)
            REQUIRE(allocator.allocate() == ptr);
        REQUIRE_THROWS_AS(allocator.allocate(), const char*);
        check_state(allocator, 65, 65);
    }
    allocator.reset();
}

TEST_CASE("PoolAllocator reset after explicit destruction", "[pool_allocator]") {
    int alive = 0;
    int destroyed = 0;
    PoolAllocator<Tracked> allocator(4);
    auto a = allocator.construct(alive, destroyed, 1);
    auto b = allocator.construct(alive, destroyed, 2);
    std::destroy_at(a);
    std::destroy_at(b);
    allocator.reset();
    REQUIRE(alive == 0);
    REQUIRE(destroyed == 2);
    check_state(allocator, 0, 4);
    auto c = allocator.construct(alive, destroyed, 3);
    REQUIRE(c == a);
    allocator.destruct(c);
    REQUIRE(destroyed == 3);
}

TEST_CASE("PoolAllocator move construction preserves fragmented state", "[pool_allocator]") {
    PoolAllocator<int> source(5);
    auto a = source.construct(10);
    auto b = source.construct(20);
    auto c = source.construct(30);
    source.destruct(b);
    PoolAllocator<int> target(std::move(source));
    check_state(target, 2, 5);
    REQUIRE(*a == 10);
    REQUIRE(*c == 30);
    auto d = target.construct(40);
    REQUIRE(d == b);
    target.destruct(c);
    target.destruct(a);
    target.destruct(d);
    check_state(target, 0, 5);
}

TEST_CASE("PoolAllocator move assignment replaces storage and preserves free list", "[pool_allocator]") {
    PoolAllocator<int> source(4);
    auto a = source.construct(11);
    auto b = source.construct(22);
    source.destruct(a);
    PoolAllocator<int> target(9);
    target.allocate();
    target = std::move(source);
    check_state(target, 1, 4);
    REQUIRE(*b == 22);
    auto c = target.construct(33);
    REQUIRE(c == a);
    target.destruct(b);
    target.destruct(c);
    check_state(target, 0, 4);
}

TEST_CASE("PoolAllocator move of empty and exhausted storage", "[pool_allocator]") {
    PoolAllocator<int> empty;
    PoolAllocator<int> target(std::move(empty));
    check_state(target, 0, 0);
    REQUIRE_THROWS_AS(target.allocate(), const char*);
    PoolAllocator<int> full(1);
    auto ptr = full.construct(5);
    target = std::move(full);
    check_state(target, 1, 1);
    REQUIRE_THROWS_AS(target.allocate(), const char*);
    REQUIRE(*ptr == 5);
    target.destruct(ptr);
    check_state(target, 0, 1);
}

TEST_CASE("PoolAllocator self move assignment", "[pool_allocator]") {
    PoolAllocator<int> allocator(3);
    auto a = allocator.construct(10);
    auto b = allocator.construct(20);
    allocator.destruct(a);
    auto& alias = allocator;
    allocator = std::move(alias);
    check_state(allocator, 1, 3);
    REQUIRE(*b == 20);
    auto c = allocator.construct(30);
    REQUIRE(c == a);
    allocator.destruct(b);
    allocator.destruct(c);
}

TEST_CASE("PoolAllocator independent instances", "[pool_allocator]") {
    PoolAllocator<int> a(2);
    PoolAllocator<int> b(2);
    auto pa = a.construct(1);
    auto pb = b.construct(2);
    REQUIRE(pa != pb);
    REQUIRE_THROWS_AS(a.deallocate(pb), const char*);
    REQUIRE_THROWS_AS(b.deallocate(pa), const char*);
    a.destruct(pa);
    a.reset();
    check_state(b, 1, 2);
    REQUIRE(*pb == 2);
    b.destruct(pb);
}

TEST_CASE("PoolAllocator exhaustive release permutations", "[pool_allocator][stress]") {
    PoolAllocator<uint64_t> allocator(6);
    std::array<size_t, 6> order{0, 1, 2, 3, 4, 5};
    do {
        std::array<uint64_t*, 6> pointers{};
        for (size_t i = 0; i < pointers.size(); ++i)
            pointers[i] = allocator.construct(i + 1);
        for (size_t i : order) {
            REQUIRE(*pointers[i] == i + 1);
            allocator.destruct(pointers[i]);
        }
        check_state(allocator, 0, 6);
        for (auto it = order.rbegin(); it != order.rend(); ++it) {
            auto ptr = allocator.construct(*it + 100);
            REQUIRE(ptr == pointers[*it]);
            pointers[*it] = ptr;
        }
        check_state(allocator, 6, 6);
        for (size_t i = 0; i < pointers.size(); ++i) {
            REQUIRE(*pointers[i] == i + 100);
            allocator.destruct(pointers[i]);
        }
        allocator.reset();
    } while (std::next_permutation(order.begin(), order.end()));
}

TEST_CASE("PoolAllocator randomized independent occupancy model", "[pool_allocator][stress]") {
    constexpr size_t operations = 8192;
    std::mt19937_64 random(UINT64_C(0x8f93cc67125bda04));

    for (size_t capacity : {1, 2, 7, 63, 64, 65, 257, 1024}) {
        PoolAllocator<Payload> allocator(capacity);
        std::vector<Payload*> slots;
        std::unordered_map<Payload*, size_t> indices;
        std::vector<bool> occupied(capacity, false);
        std::vector<uint64_t> seeds(capacity, 0);
        std::vector<Payload*> live;
        std::vector<Payload*> free;

        for (size_t i = 0; i < capacity; ++i) {
            auto ptr = allocator.allocate();
            REQUIRE(indices.emplace(ptr, i).second);
            slots.push_back(ptr);
        }
        allocator.reset();
        free.assign(slots.rbegin(), slots.rend());

        for (size_t step = 0; step < operations; ++step) {
            auto action = random() % 16;
            if (action == 0 && !live.empty()) {
                auto ptr = live[random() % live.size()];
                auto idx = indices.at(ptr);
                REQUIRE(ptr->words == Payload(seeds[idx]).words);
                REQUIRE_THROWS_AS(allocator.deallocate(nullptr), const char*);
                if (!free.empty())
                    REQUIRE_THROWS_AS(allocator.deallocate(free.back()), const char*);
            } else if (action < 9) {
                if (free.empty()) {
                    REQUIRE_THROWS_AS(allocator.allocate(), const char*);
                } else {
                    auto seed = random();
                    auto expected = free.back();
                    auto ptr = allocator.construct(seed);
                    REQUIRE(ptr == expected);
                    REQUIRE(indices.count(ptr) == 1);
                    auto idx = indices.at(ptr);
                    REQUIRE(!occupied[idx]);
                    REQUIRE(reinterpret_cast<uintptr_t>(ptr) % alignof(Payload) == 0);
                    REQUIRE(ptr->words == Payload(seed).words);
                    occupied[idx] = true;
                    seeds[idx] = seed;
                    live.push_back(ptr);
                    free.pop_back();
                }
            } else if (action == 15) {
                for (auto ptr : live) {
                    auto idx = indices.at(ptr);
                    REQUIRE(ptr->words == Payload(seeds[idx]).words);
                    std::destroy_at(ptr);
                    occupied[idx] = false;
                }
                allocator.reset();
                live.clear();
                free.assign(slots.rbegin(), slots.rend());
            } else if (!live.empty()) {
                auto pos = random() % live.size();
                auto ptr = live[pos];
                auto idx = indices.at(ptr);
                REQUIRE(occupied[idx]);
                REQUIRE(ptr->words == Payload(seeds[idx]).words);
                if (action & 1) {
                    allocator.destruct(ptr);
                } else {
                    std::destroy_at(ptr);
                    allocator.deallocate(ptr);
                }
                occupied[idx] = false;
                live[pos] = live.back();
                live.pop_back();
                free.push_back(ptr);
            } else {
                REQUIRE_THROWS_AS(allocator.deallocate(nullptr), const char*);
            }

            check_state(allocator, live.size(), capacity);
            REQUIRE(live.size() + free.size() == capacity);
            if (step % 31 == 0) {
                auto occupied_count = static_cast<size_t>(std::count(occupied.begin(), occupied.end(), true));
                REQUIRE(occupied_count == live.size());
                for (auto ptr : live) {
                    auto idx = indices.at(ptr);
                    REQUIRE(occupied[idx]);
                    REQUIRE(ptr->words == Payload(seeds[idx]).words);
                }
            }
        }

        for (auto ptr : live) {
            REQUIRE(ptr->words == Payload(seeds[indices.at(ptr)]).words);
            allocator.destruct(ptr);
        }
        check_state(allocator, 0, capacity);
        std::unordered_set<Payload*> recovered;
        for (size_t i = 0; i < capacity; ++i) {
            auto ptr = allocator.allocate();
            REQUIRE(indices.count(ptr) == 1);
            REQUIRE(recovered.insert(ptr).second);
        }
        REQUIRE_THROWS_AS(allocator.allocate(), const char*);
        check_state(allocator, capacity, capacity);
        for (auto ptr : recovered)
            allocator.deallocate(ptr);
        check_state(allocator, 0, capacity);
    }
}

TEST_CASE("PoolAllocator large fragmented refill preserves live data", "[pool_allocator][stress]") {
    constexpr size_t capacity = 65536;
    PoolAllocator<Payload> allocator(capacity);
    std::vector<Payload*> pointers;
    std::vector<uint64_t> seeds;
    std::vector<size_t> order;
    std::unordered_set<Payload*> addresses;
    std::mt19937_64 random(UINT64_C(0x2bd0d6aa71cbe107));
    pointers.reserve(capacity);
    seeds.reserve(capacity);
    order.reserve(capacity);
    addresses.reserve(capacity);

    for (size_t i = 0; i < capacity; ++i) {
        auto seed = random();
        auto ptr = allocator.construct(seed);
        REQUIRE(addresses.insert(ptr).second);
        REQUIRE(reinterpret_cast<uintptr_t>(ptr) % alignof(Payload) == 0);
        pointers.push_back(ptr);
        seeds.push_back(seed);
        order.push_back(i);
    }
    check_state(allocator, capacity, capacity);

    for (size_t round = 0; round < 8; ++round) {
        std::shuffle(order.begin(), order.end(), random);
        for (size_t j = 0; j < capacity / 2; ++j) {
            auto i = order[j];
            REQUIRE(pointers[i]->words == Payload(seeds[i]).words);
            allocator.destruct(pointers[i]);
        }
        check_state(allocator, capacity / 2, capacity);
        for (size_t j = capacity / 2; j < capacity; ++j) {
            auto i = order[j];
            REQUIRE(pointers[i]->words == Payload(seeds[i]).words);
        }
        for (size_t j = capacity / 2; j > 0; --j) {
            auto i = order[j - 1];
            seeds[i] = random();
            auto ptr = allocator.construct(seeds[i]);
            REQUIRE(ptr == pointers[i]);
            pointers[i] = ptr;
        }
        check_state(allocator, capacity, capacity);
        REQUIRE_THROWS_AS(allocator.allocate(), const char*);
        for (size_t i = 0; i < capacity; ++i)
            REQUIRE(pointers[i]->words == Payload(seeds[i]).words);
    }

    for (auto i : order)
        allocator.destruct(pointers[i]);
    check_state(allocator, 0, capacity);
    std::unordered_set<Payload*> recovered;
    for (size_t i = 0; i < capacity; ++i) {
        auto ptr = allocator.allocate();
        REQUIRE(addresses.count(ptr) == 1);
        REQUIRE(recovered.insert(ptr).second);
    }
    REQUIRE_THROWS_AS(allocator.allocate(), const char*);
    for (auto ptr : recovered)
        allocator.deallocate(ptr);
    check_state(allocator, 0, capacity);
}
