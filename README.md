# AllocatorsXX

A header-only C++23 library providing specialized memory allocation strategies
and low-level memory management mechanisms.

Part of the ProjectOnXX library collection.

## Components

| Allocator | Description | Status |
|---|---|---|
| LinearAllocator | Sequential memory allocation | Planned |
| StackAllocator | LIFO allocation and deallocation | Planned |
| ArenaAllocator | Expandable block-based memory allocation | Planned |
| PoolAllocator | Fixed-size object allocation | Planned |
| FreeListAllocator | Allocation using reusable free memory regions | Planned |
| SlabAllocator | Slab-based allocation for fixed-size objects | Planned |

## Design Goals

- Header-only architecture
- Single-threaded allocation strategies
- Explicit memory ownership
- RAII-based resource management
- Object lifetime management
- Memory alignment support
- Exception safety
- Minimal allocation overhead
- No external runtime dependencies

## Project Structure

```text
AllocatorsXX/
├── include/
│   └── allocators/
│       ├── ArenaAllocator.hpp
│       ├── FreeListAllocator.hpp
│       ├── LinearAllocator.hpp
│       ├── PoolAllocator.hpp
│       ├── SlabAllocator.hpp
│       └── StackAllocator.hpp
├── tests/
│   ├── allocators/
│   │   ├── arena_allocator_tests.cpp
│   │   ├── free_list_allocator_tests.cpp
│   │   ├── linear_allocator_tests.cpp
│   │   ├── pool_allocator_tests.cpp
│   │   ├── slab_allocator_tests.cpp
│   │   └── stack_allocator_tests.cpp
│   ├── CMakeLists.txt
│   └── initialization.cpp
├── .gitattributes
├── .gitignore
├── CMakeLists.txt
└── README.md
```

## Requirements

- C++23 compatible compiler
- CMake 3.25 or newer
- Catch2 v3 for testing

## Target Platforms

| Platform | Compiler |
|---|---|
| Windows | MSVC |
| Windows | Clang-cl |
| Linux | GCC |
| Linux | Clang |

## Build

```bash
cmake -S . -B _build -DCMAKE_BUILD_TYPE=Release
cmake --build _build --config Release
```

## Testing

Tests are implemented using Catch2 and registered through CTest.

```bash
ctest --test-dir _build -C Release --output-on-failure
```

Tests can be disabled during configuration:

```bash
cmake -S . -B _build -DALLOCATORSXX_BUILD_TESTS=OFF
```

Catch2 is automatically downloaded through CMake FetchContent if a compatible
version is not installed.

## Integration

AllocatorsXX can be integrated directly into an existing CMake project.

```cmake
add_subdirectory(AllocatorsXX)

target_link_libraries(Target PRIVATE AllocatorsXX::AllocatorsXX)
```

Allocator headers can be included directly:

```cpp
#include <allocators/LinearAllocator.hpp>
#include <allocators/StackAllocator.hpp>
#include <allocators/ArenaAllocator.hpp>
#include <allocators/PoolAllocator.hpp>
#include <allocators/FreeListAllocator.hpp>
#include <allocators/SlabAllocator.hpp>
```

## Version

Current version: `0.1.0` (in development).

The initial release focuses on single-threaded memory allocation strategies.

## Scope

Concurrent allocation, lock-free allocation, STL allocator adapters and
polymorphic memory resources are outside the scope of version 0.1.0.