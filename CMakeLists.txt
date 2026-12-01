cmake_minimum_required(VERSION 3.25)

project(AllocatorsXX
        VERSION 0.1.0
        LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ALLOCATORSXX_BUILD_TESTS "Build AllocatorsXX tests" ${PROJECT_IS_TOP_LEVEL})

add_library(AllocatorsXX INTERFACE)
add_library(AllocatorsXX::AllocatorsXX ALIAS AllocatorsXX)

target_compile_features(AllocatorsXX INTERFACE cxx_std_23)

target_include_directories(AllocatorsXX INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

if(WIN32)
    target_compile_definitions(AllocatorsXX INTERFACE
            NOMINMAX
            WIN32_LEAN_AND_MEAN
    )
endif()

if(ALLOCATORSXX_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()