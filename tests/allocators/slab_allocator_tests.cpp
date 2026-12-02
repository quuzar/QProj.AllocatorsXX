#include <catch2/catch_test_macros.hpp>
#include <allocators/SlabAllocator.hpp>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

using QProj::Allocator::SlabAllocator;

namespace {
    constexpr uint64_t slots = 64;
    constexpr uint64_t missing = UINT64_MAX;

    template<typename T>
    uintptr_t address(T* ptr) {
        return reinterpret_cast<uintptr_t>(ptr);
    }

    template<typename T>
    void check_state(const SlabAllocator<T>& allocator, uint64_t used, uint64_t capacity) {
        REQUIRE(allocator.size() == used);
        REQUIRE(allocator.capacity() == capacity);
        REQUIRE(allocator.remaining() == capacity - used);
    }

    template<typename F>
    void check_error(F&& fn, std::string_view expected) {
        bool caught = false;
        try {
            std::forward<F>(fn)();
        } catch (const char* error) {
            REQUIRE(std::string_view(error) == expected);
            caught = true;
        }
        REQUIRE(caught);
    }

    template<typename T>
    std::vector<T*> sorted_slots(SlabAllocator<T>& allocator) {
        std::vector<T*> result;
        result.reserve(allocator.capacity());
        for (uint64_t i = 0; i < allocator.capacity(); ++i)
            result.push_back(allocator.allocate());
        std::sort(result.begin(), result.end(), [](T* a, T* b) {
            return address(a) < address(b);
        });
        for (uint64_t i = 0; i < result.size(); ++i) {
            REQUIRE(address(result[i]) % alignof(T) == 0);
            if (i != 0)
                REQUIRE(address(result[i]) - address(result[i - 1]) >= sizeof(T));
            if (i % slots != 0)
                REQUIRE(address(result[i]) - address(result[i - 1]) == sizeof(T));
        }
        check_state(allocator, allocator.capacity(), allocator.capacity());
        return result;
    }

    struct Tracked {
        uint64_t* alive{};
        uint64_t* destroyed{};
        uint64_t value{};

        Tracked(uint64_t& alive, uint64_t& destroyed, uint64_t value) {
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

    struct Reentrant {
        uint64_t value{};
        explicit Reentrant(uint64_t value) {
            this->value = value;
        }
        Reentrant(SlabAllocator<Reentrant>& allocator, Reentrant*& nested) {
            nested = allocator.construct(42);
            throw std::runtime_error("Outer construction failed");
        }
    };

    struct Odd {
        std::array<std::byte, 17> data{};
    };

    template<size_t Alignment>
    struct alignas(Alignment) Aligned {
        uint64_t value{};
    };

    struct alignas(64) Payload {
        std::array<uint64_t, 8> words{};
        explicit Payload(uint64_t seed) {
            for (size_t i = 0; i < words.size(); ++i)
                words[i] = seed ^ (UINT64_C(0x9e3779b97f4a7c15) * (i + 1));
        }
    };

    template<typename T>
    void check_layout() {
        SlabAllocator<T> allocator(3);
        auto ptrs = sorted_slots(allocator);
        for (auto ptr : ptrs)
            allocator.deallocate(ptr);
        check_state(allocator, 0, 192);
        REQUIRE(sorted_slots(allocator) == ptrs);
        allocator.reset();
        check_state(allocator, 0, 192);
    }

    struct ReferenceModel {
        std::vector<uint8_t> occupied;
        explicit ReferenceModel(uint64_t capacity) {
            occupied.resize(capacity);
        }

        uint64_t find() const {
            uint64_t empty = missing;
            for (uint64_t i = 0; i < occupied.size(); i += slots) {
                uint64_t count = 0;
                uint64_t first = missing;
                for (uint64_t j = 0; j < slots; ++j) {
                    if (occupied[i + j])
                        ++count;
                    else if (first == missing)
                        first = i + j;
                }
                if (count != 0 && count != slots)
                    return first;
                if (count == 0)
                    empty = i;
            }
            return empty;
        }
    };
}

TEST_CASE("SlabAllocator type properties", "[slab_allocator]") {
    using A = SlabAllocator<uint64_t>;
    REQUIRE(std::is_default_constructible_v<A>);
    REQUIRE_FALSE(std::is_copy_constructible_v<A>);
    REQUIRE_FALSE(std::is_copy_assignable_v<A>);
    REQUIRE(std::is_nothrow_move_constructible_v<A>);
    REQUIRE(std::is_nothrow_move_assignable_v<A>);
    REQUIRE(std::is_nothrow_destructible_v<A>);
}

TEST_CASE("SlabAllocator default construction", "[slab_allocator]") {
    SlabAllocator<int> allocator;
    check_state(allocator, 0, 0);
    check_error([&] { allocator.allocate(); }, "Free container");
    check_error([&] { allocator.deallocate(nullptr); }, "Invalid pointer");
    allocator.reset();
    check_state(allocator, 0, 0);
}

TEST_CASE("SlabAllocator zero slab count is rejected", "[slab_allocator]") {
    check_error([] { SlabAllocator<int> allocator(0); }, "Size less than 1");
}

TEST_CASE("SlabAllocator rejects storage size overflow", "[slab_allocator]") {
    check_error([] { SlabAllocator<uint8_t> allocator(UINT64_MAX); }, "Size overflow");
    check_error([] { SlabAllocator<uint64_t> allocator(SIZE_MAX / (sizeof(uint64_t) * 64) + 1); }, "Size overflow");
    check_error([] { SlabAllocator<Aligned<4096>> allocator(UINT64_MAX); }, "Size overflow");
}

TEST_CASE("SlabAllocator capacity counts objects not slabs", "[slab_allocator]") {
    for (uint64_t n : {1, 2, 3, 7, 64, 65, 128}) {
        SlabAllocator<uint8_t> allocator(n);
        check_state(allocator, 0, n * slots);
        allocator.allocate();
        check_state(allocator, 1, n * slots);
    }
}

TEST_CASE("SlabAllocator single slab fills all 64 bits", "[slab_allocator]") {
    SlabAllocator<uint64_t> allocator(1);
    std::array<uint64_t*, 64> ptrs{};
    for (uint64_t i = 0; i < slots; ++i) {
        ptrs[i] = allocator.construct(i + 100);
        REQUIRE(address(ptrs[i]) == address(ptrs[0]) + i * sizeof(uint64_t));
        check_state(allocator, i + 1, 64);
    }
    check_error([&] { allocator.allocate(); }, "Container overflow");
    for (uint64_t i = 0; i < slots; ++i)
        REQUIRE(*ptrs[i] == i + 100);
    for (uint64_t i = slots; i != 0; --i)
        allocator.destruct(ptrs[i - 1]);
    check_state(allocator, 0, 64);
}

TEST_CASE("SlabAllocator every individual bit can be reused", "[slab_allocator]") {
    SlabAllocator<uint64_t> allocator(1);
    auto ptrs = sorted_slots(allocator);
    for (uint64_t i = 0; i < slots; ++i) {
        allocator.deallocate(ptrs[i]);
        check_state(allocator, 63, 64);
        check_error([&] { allocator.deallocate(ptrs[i]); }, "Invalid pointer");
        REQUIRE(allocator.allocate() == ptrs[i]);
        check_state(allocator, 64, 64);
    }
}

TEST_CASE("SlabAllocator every pair of free bits is selected in ascending order", "[slab_allocator][stress]") {
    SlabAllocator<uint64_t> allocator(1);
    auto ptrs = sorted_slots(allocator);
    for (uint64_t a = 0; a < slots; ++a) {
        for (uint64_t b = a + 1; b < slots; ++b) {
            allocator.deallocate(ptrs[b]);
            allocator.deallocate(ptrs[a]);
            REQUIRE(allocator.allocate() == ptrs[a]);
            REQUIRE(allocator.allocate() == ptrs[b]);
            check_state(allocator, 64, 64);
        }
    }
}

TEST_CASE("SlabAllocator repeated exhaustion leaves state unchanged", "[slab_allocator]") {
    SlabAllocator<uint32_t> allocator(3);
    auto ptrs = sorted_slots(allocator);
    for (uint64_t i = 0; i < 128; ++i) {
        check_error([&] { allocator.allocate(); }, "Container overflow");
        check_state(allocator, 192, 192);
    }
    allocator.deallocate(ptrs.back());
    REQUIRE(allocator.allocate() == ptrs.back());
}

TEST_CASE("SlabAllocator chooses last empty slab", "[slab_allocator]") {
    SlabAllocator<uint64_t> allocator(4);
    auto ptrs = sorted_slots(allocator);
    allocator.reset();
    REQUIRE(allocator.allocate() == ptrs[192]);
    for (uint64_t i = 193; i < 256; ++i)
        REQUIRE(allocator.allocate() == ptrs[i]);
    REQUIRE(allocator.allocate() == ptrs[128]);
}

TEST_CASE("SlabAllocator partial slab has priority over empty slabs", "[slab_allocator]") {
    SlabAllocator<uint64_t> allocator(4);
    auto ptrs = sorted_slots(allocator);
    for (uint64_t i = 0; i < 64; ++i)
        allocator.deallocate(ptrs[i]);
    for (uint64_t i = 192; i < 256; ++i)
        allocator.deallocate(ptrs[i]);
    allocator.deallocate(ptrs[70]);
    allocator.deallocate(ptrs[127]);
    REQUIRE(allocator.allocate() == ptrs[70]);
    REQUIRE(allocator.allocate() == ptrs[127]);
    REQUIRE(allocator.allocate() == ptrs[192]);
}

TEST_CASE("SlabAllocator first partial slab has priority", "[slab_allocator]") {
    SlabAllocator<uint64_t> allocator(4);
    auto ptrs = sorted_slots(allocator);
    for (uint64_t i : {255, 190, 100, 63, 0})
        allocator.deallocate(ptrs[i]);
    for (uint64_t i : {0, 63, 100, 190, 255})
        REQUIRE(allocator.allocate() == ptrs[i]);
    check_state(allocator, 256, 256);
}

TEST_CASE("SlabAllocator transitions between empty partial and full", "[slab_allocator]") {
    SlabAllocator<uint64_t> allocator(2);
    auto ptrs = sorted_slots(allocator);
    for (uint64_t cycle = 0; cycle < 16; ++cycle) {
        for (uint64_t i = 64; i < 128; ++i)
            allocator.deallocate(ptrs[i]);
        check_state(allocator, 64, 128);
        allocator.deallocate(ptrs[63]);
        REQUIRE(allocator.allocate() == ptrs[63]);
        for (uint64_t i = 64; i < 128; ++i)
            REQUIRE(allocator.allocate() == ptrs[i]);
        check_state(allocator, 128, 128);
    }
}

TEST_CASE("SlabAllocator frees cells in arbitrary order", "[slab_allocator]") {
    SlabAllocator<uint64_t> allocator(5);
    auto ptrs = sorted_slots(allocator);
    auto order = ptrs;
    std::mt19937_64 rng(0x628493);
    std::shuffle(order.begin(), order.end(), rng);
    uint64_t count = order.size();
    for (auto ptr : order) {
        allocator.deallocate(ptr);
        check_state(allocator, --count, 320);
    }
    REQUIRE(sorted_slots(allocator) == ptrs);
}

TEST_CASE("SlabAllocator rejects null and foreign pointers", "[slab_allocator]") {
    SlabAllocator<uint64_t> a(2);
    SlabAllocator<uint64_t> b(2);
    auto pa = a.construct(11);
    auto pb = b.construct(22);
    uint64_t outside = 33;
    for (auto ptr : std::array<uint64_t*, 3>{nullptr, pb, &outside}) {
        check_error([&] { a.deallocate(ptr); }, "Invalid pointer");
        check_state(a, 1, 128);
    }
    REQUIRE(*pa == 11);
    REQUIRE(*pb == 22);
    a.destruct(pa);
    b.destruct(pb);
}

TEST_CASE("SlabAllocator rejects interior and out of range addresses", "[slab_allocator]") {
    SlabAllocator<Odd> allocator(2);
    auto ptrs = sorted_slots(allocator);
    for (auto index : {0, 63, 64, 127}) {
        for (uint64_t offset = 1; offset < sizeof(Odd); ++offset) {
            auto ptr = reinterpret_cast<Odd*>(address(ptrs[index]) + offset);
            check_error([&] { allocator.deallocate(ptr); }, "Invalid pointer");
        }
    }
    auto beyond = reinterpret_cast<Odd*>(address(ptrs.back()) + sizeof(Odd));
    check_error([&] { allocator.deallocate(beyond); }, "Invalid pointer");
    check_state(allocator, 128, 128);
}

TEST_CASE("SlabAllocator rejects unallocated slots and double free", "[slab_allocator]") {
    SlabAllocator<uint64_t> allocator(2);
    auto ptrs = sorted_slots(allocator);
    allocator.reset();
    auto ptr = allocator.allocate();
    for (uint64_t i = 0; i < ptrs.size(); ++i) {
        if (ptrs[i] != ptr)
            check_error([&] { allocator.deallocate(ptrs[i]); }, "Invalid pointer");
    }
    allocator.deallocate(ptr);
    check_error([&] { allocator.deallocate(ptr); }, "Invalid pointer");
    check_state(allocator, 0, 128);
}

TEST_CASE("SlabAllocator supports external construction and destruction", "[slab_allocator]") {
    SlabAllocator<Tracked> allocator(2);
    uint64_t alive = 0;
    uint64_t destroyed = 0;
    auto ptr = allocator.allocate();
    REQUIRE(alive == 0);
    std::construct_at(ptr, alive, destroyed, 33);
    REQUIRE(alive == 1);
    REQUIRE(ptr->value == 33);
    std::destroy_at(ptr);
    REQUIRE(alive == 0);
    REQUIRE(destroyed == 1);
    REQUIRE(allocator.size() == 1);
    allocator.deallocate(ptr);
    check_state(allocator, 0, 128);
}

TEST_CASE("SlabAllocator constructs and destroys nontrivial objects", "[slab_allocator]") {
    SlabAllocator<Tracked> allocator(3);
    uint64_t alive = 0;
    uint64_t destroyed = 0;
    std::vector<Tracked*> ptrs;
    for (uint64_t i = 0; i < 192; ++i)
        ptrs.push_back(allocator.construct(alive, destroyed, i));
    REQUIRE(alive == 192);
    REQUIRE(destroyed == 0);
    for (uint64_t i = 0; i < ptrs.size(); ++i)
        REQUIRE(ptrs[i]->value == i);
    std::mt19937_64 rng(87310);
    std::shuffle(ptrs.begin(), ptrs.end(), rng);
    for (auto ptr : ptrs)
        allocator.destruct(ptr);
    REQUIRE(alive == 0);
    REQUIRE(destroyed == 192);
    check_state(allocator, 0, 192);
}

TEST_CASE("SlabAllocator perfect forwarding and move only objects", "[slab_allocator]") {
    SlabAllocator<Forwarded> allocator(1);
    int ref = 17;
    auto value = std::make_unique<int>(21);
    auto ptr = allocator.construct(std::move(value), ref);
    REQUIRE(value == nullptr);
    REQUIRE(*ptr->value == 21);
    REQUIRE(ptr->reference == &ref);
    allocator.destruct(ptr);
    check_state(allocator, 0, 64);
}

TEST_CASE("SlabAllocator construction rollback in empty slab", "[slab_allocator]") {
    SlabAllocator<Throwing> allocator(2);
    auto ptr = allocator.allocate();
    allocator.deallocate(ptr);
    for (uint64_t i = 0; i < 128; ++i) {
        REQUIRE_THROWS_AS(allocator.construct(true, i), std::runtime_error);
        check_state(allocator, 0, 128);
    }
    auto object = allocator.construct(false, 77);
    REQUIRE(object == ptr);
    REQUIRE(object->value == 77);
    allocator.destruct(object);
}

TEST_CASE("SlabAllocator construction rollback at last free bit", "[slab_allocator]") {
    SlabAllocator<Throwing> allocator(2);
    auto ptrs = sorted_slots(allocator);
    for (uint64_t i = 0; i < ptrs.size(); ++i) {
        allocator.deallocate(ptrs[i]);
        REQUIRE_THROWS_AS(allocator.construct(true, i), std::runtime_error);
        check_state(allocator, 127, 128);
        REQUIRE(allocator.allocate() == ptrs[i]);
    }
    check_state(allocator, 128, 128);
}

TEST_CASE("SlabAllocator full storage does not invoke object constructor", "[slab_allocator]") {
    SlabAllocator<Throwing> allocator(1);
    sorted_slots(allocator);
    check_error([&] { allocator.construct(true, 5); }, "Container overflow");
    check_state(allocator, 64, 64);
}

TEST_CASE("SlabAllocator reentrant rollback preserves nested allocation", "[slab_allocator]") {
    SlabAllocator<Reentrant> allocator(1);
    auto expected = allocator.allocate();
    allocator.deallocate(expected);
    Reentrant* nested = nullptr;
    REQUIRE_THROWS_AS(allocator.construct(allocator, nested), std::runtime_error);
    REQUIRE(nested != nullptr);
    REQUIRE(nested->value == 42);
    check_state(allocator, 1, 64);
    auto object = allocator.construct(53);
    REQUIRE(object == expected);
    REQUIRE(object != nested);
    allocator.destruct(object);
    allocator.destruct(nested);
    check_state(allocator, 0, 64);
}

TEST_CASE("SlabAllocator layout for small and odd sized types", "[slab_allocator]") {
    check_layout<uint8_t>();
    check_layout<uint16_t>();
    check_layout<uint32_t>();
    check_layout<uint64_t>();
    check_layout<Odd>();
    check_layout<std::array<std::byte, 3>>();
    check_layout<std::array<std::byte, 255>>();
}

TEST_CASE("SlabAllocator extended alignment", "[slab_allocator]") {
    check_layout<Aligned<16>>();
    check_layout<Aligned<32>>();
    check_layout<Aligned<64>>();
    check_layout<Aligned<128>>();
    check_layout<Aligned<256>>();
    check_layout<Aligned<512>>();
    check_layout<Aligned<1024>>();
    check_layout<Aligned<4096>>();
    SlabAllocator<Aligned<4096>> allocator(2);
    for (uint64_t i = 0; i < allocator.capacity(); ++i) {
        auto ptr = allocator.construct();
        REQUIRE(address(ptr) % 4096 == 0);
        ptr->value = i;
        REQUIRE(ptr->value == i);
    }
    allocator.reset();
}

TEST_CASE("SlabAllocator reset restores all slots after partial use", "[slab_allocator]") {
    SlabAllocator<uint64_t> allocator(4);
    auto ptrs = sorted_slots(allocator);
    for (uint64_t i = 0; i < ptrs.size(); i += 3)
        allocator.deallocate(ptrs[i]);
    allocator.reset();
    allocator.reset();
    check_state(allocator, 0, 256);
    REQUIRE(sorted_slots(allocator) == ptrs);
}

TEST_CASE("SlabAllocator reset after explicit object destruction", "[slab_allocator]") {
    SlabAllocator<Tracked> allocator(2);
    uint64_t alive = 0;
    uint64_t destroyed = 0;
    std::vector<Tracked*> ptrs;
    for (uint64_t i = 0; i < 100; ++i)
        ptrs.push_back(allocator.construct(alive, destroyed, i));
    for (auto ptr : ptrs)
        std::destroy_at(ptr);
    REQUIRE(alive == 0);
    REQUIRE(destroyed == 100);
    allocator.reset();
    check_state(allocator, 0, 128);
    REQUIRE(destroyed == 100);
}

TEST_CASE("SlabAllocator move construction preserves objects and bitmap state", "[slab_allocator]") {
    SlabAllocator<uint64_t> source(3);
    auto ptrs = sorted_slots(source);
    for (uint64_t i = 0; i < ptrs.size(); ++i)
        std::construct_at(ptrs[i], i + 50);
    source.destruct(ptrs[63]);
    source.destruct(ptrs[130]);
    SlabAllocator<uint64_t> target(std::move(source));
    check_state(target, 190, 192);
    for (uint64_t i = 0; i < ptrs.size(); ++i) {
        if (i != 63 && i != 130)
            REQUIRE(*ptrs[i] == i + 50);
    }
    REQUIRE(target.construct(1) == ptrs[63]);
    REQUIRE(target.construct(2) == ptrs[130]);
    for (auto ptr : ptrs)
        target.destruct(ptr);
    check_state(target, 0, 192);
}

TEST_CASE("SlabAllocator move assignment replaces storage", "[slab_allocator]") {
    SlabAllocator<uint64_t> source(3);
    SlabAllocator<uint64_t> target(1);
    auto old = target.construct(7);
    target.destruct(old);
    auto ptrs = sorted_slots(source);
    source.deallocate(ptrs[64]);
    source.deallocate(ptrs[191]);
    target = std::move(source);
    check_state(target, 190, 192);
    REQUIRE(target.allocate() == ptrs[64]);
    REQUIRE(target.allocate() == ptrs[191]);
    check_state(target, 192, 192);
}

TEST_CASE("SlabAllocator move of empty and full storage", "[slab_allocator]") {
    SlabAllocator<int> empty;
    SlabAllocator<int> target(std::move(empty));
    check_state(target, 0, 0);
    SlabAllocator<int> full(2);
    auto ptrs = sorted_slots(full);
    target = std::move(full);
    check_state(target, 128, 128);
    check_error([&] { target.allocate(); }, "Container overflow");
    target.deallocate(ptrs[0]);
    REQUIRE(target.allocate() == ptrs[0]);
}

TEST_CASE("SlabAllocator self move assignment preserves state", "[slab_allocator]") {
    SlabAllocator<uint64_t> allocator(2);
    auto ptr = allocator.construct(123);
    auto& alias = allocator;
    allocator = std::move(alias);
    check_state(allocator, 1, 128);
    REQUIRE(*ptr == 123);
    allocator.destruct(ptr);
}

TEST_CASE("SlabAllocator independent instances", "[slab_allocator]") {
    SlabAllocator<uint64_t> a(1);
    SlabAllocator<uint64_t> b(1);
    auto pa = a.construct(123);
    auto pb = b.construct(456);
    REQUIRE(pa != pb);
    a.destruct(pa);
    a.reset();
    REQUIRE(*pb == 456);
    check_state(b, 1, 64);
    b.destruct(pb);
}

TEST_CASE("SlabAllocator exhaustive small slab state combinations", "[slab_allocator][stress]") {
    SlabAllocator<uint64_t> allocator(3);
    auto ptrs = sorted_slots(allocator);
    std::array<uint64_t, 5> counts{0, 1, 32, 63, 64};
    for (auto a : counts) {
        for (auto b : counts) {
            for (auto c : counts) {
                allocator.reset();
                REQUIRE(sorted_slots(allocator) == ptrs);
                ReferenceModel model(192);
                std::array<uint64_t, 3> wanted{a, b, c};
                uint64_t used = 0;
                for (uint64_t slab = 0; slab < 3; ++slab) {
                    for (uint64_t bit = 0; bit < slots; ++bit) {
                        auto idx = slab * slots + bit;
                        if (bit < wanted[slab]) {
                            model.occupied[idx] = 1;
                            ++used;
                        } else {
                            allocator.deallocate(ptrs[idx]);
                        }
                    }
                }
                check_state(allocator, used, 192);
                auto expected = model.find();
                if (expected == missing) {
                    check_error([&] { allocator.allocate(); }, "Container overflow");
                } else {
                    REQUIRE(allocator.allocate() == ptrs[expected]);
                    check_state(allocator, used + 1, 192);
                }
            }
        }
    }
}

TEST_CASE("SlabAllocator randomized independent reference model", "[slab_allocator][stress]") {
    std::mt19937_64 rng(0x4ab9347d);
    for (uint64_t slab_count : {1, 2, 3, 4, 7, 16, 33, 65}) {
        SlabAllocator<Payload> allocator(slab_count);
        auto ptrs = sorted_slots(allocator);
        allocator.reset();
        ReferenceModel model(ptrs.size());
        std::vector<uint64_t> seeds(ptrs.size());
        std::vector<uint64_t> live;
        for (uint64_t step = 0; step < 8192; ++step) {
            auto op = rng() % 100;
            if (op < 55 || live.empty()) {
                auto expected = model.find();
                if (expected == missing) {
                    check_error([&] { allocator.allocate(); }, "Container overflow");
                } else {
                    auto seed = rng();
                    auto ptr = allocator.construct(seed);
                    REQUIRE(ptr == ptrs[expected]);
                    REQUIRE(ptr->words == Payload(seed).words);
                    model.occupied[expected] = 1;
                    seeds[expected] = seed;
                    live.push_back(expected);
                }
            } else if (op < 97) {
                auto pos = rng() % live.size();
                auto idx = live[pos];
                REQUIRE(ptrs[idx]->words == Payload(seeds[idx]).words);
                allocator.destruct(ptrs[idx]);
                model.occupied[idx] = 0;
                live[pos] = live.back();
                live.pop_back();
                if (step % 17 == 0)
                    check_error([&] { allocator.deallocate(ptrs[idx]); }, "Invalid pointer");
            } else {
                for (auto idx : live) {
                    REQUIRE(ptrs[idx]->words == Payload(seeds[idx]).words);
                    std::destroy_at(ptrs[idx]);
                }
                allocator.reset();
                std::fill(model.occupied.begin(), model.occupied.end(), 0);
                live.clear();
            }
            check_state(allocator, live.size(), ptrs.size());
            if (step % 31 == 0) {
                for (auto idx : live)
                    REQUIRE(ptrs[idx]->words == Payload(seeds[idx]).words);
            }
        }
        for (auto idx : live) {
            REQUIRE(ptrs[idx]->words == Payload(seeds[idx]).words);
            allocator.destruct(ptrs[idx]);
        }
        check_state(allocator, 0, ptrs.size());
        REQUIRE(sorted_slots(allocator) == ptrs);
    }
}

TEST_CASE("SlabAllocator large fragmented refill preserves live objects", "[slab_allocator][stress]") {
    constexpr uint64_t capacity = 65536;
    SlabAllocator<Payload> allocator(capacity / slots);
    auto ptrs = sorted_slots(allocator);
    std::vector<uint64_t> seeds(capacity);
    for (uint64_t i = 0; i < capacity; ++i) {
        seeds[i] = i;
        std::construct_at(ptrs[i], seeds[i]);
    }
    std::mt19937_64 rng(0xc15b7a4d);
    std::vector<uint64_t> order(capacity);
    for (uint64_t i = 0; i < capacity; ++i)
        order[i] = i;
    std::vector<uint8_t> free(capacity);
    auto base = address(ptrs.front());
    for (uint64_t cycle = 0; cycle < 8; ++cycle) {
        std::shuffle(order.begin(), order.end(), rng);
        for (uint64_t i = 0; i < capacity / 2; ++i) {
            auto idx = order[i];
            REQUIRE(ptrs[idx]->words == Payload(seeds[idx]).words);
            allocator.destruct(ptrs[idx]);
            free[idx] = 1;
        }
        check_state(allocator, capacity / 2, capacity);
        for (uint64_t i = 0; i < capacity / 2; ++i) {
            auto seed = rng();
            auto ptr = allocator.construct(seed);
            REQUIRE(address(ptr) >= base);
            auto diff = address(ptr) - base;
            REQUIRE(diff % sizeof(Payload) == 0);
            auto idx = diff / sizeof(Payload);
            REQUIRE(idx < capacity);
            REQUIRE(ptr == ptrs[idx]);
            REQUIRE(free[idx] == 1);
            free[idx] = 0;
            seeds[idx] = seed;
        }
        check_state(allocator, capacity, capacity);
        check_error([&] { allocator.allocate(); }, "Container overflow");
        for (uint64_t i = 0; i < capacity; ++i)
            REQUIRE(ptrs[i]->words == Payload(seeds[i]).words);
    }
    for (auto ptr : ptrs)
        allocator.destruct(ptr);
    check_state(allocator, 0, capacity);
    REQUIRE(sorted_slots(allocator) == ptrs);
}
