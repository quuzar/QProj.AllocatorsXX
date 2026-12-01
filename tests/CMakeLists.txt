find_package(Catch2 3.16.1 CONFIG QUIET)

if(NOT Catch2_FOUND)
    include(FetchContent)

    FetchContent_Declare(
            Catch2
            GIT_REPOSITORY https://github.com/catchorg/Catch2.git
            GIT_TAG v3.16.1
            GIT_SHALLOW TRUE
    )

    FetchContent_MakeAvailable(Catch2)

    list(APPEND CMAKE_MODULE_PATH "${catch2_SOURCE_DIR}/extras")
endif()

file(GLOB_RECURSE TEST_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp"
)

add_executable(AllocatorsXXTests ${TEST_SOURCES})

target_link_libraries(AllocatorsXXTests PRIVATE
        AllocatorsXX::AllocatorsXX
        Catch2::Catch2WithMain
)

include(Catch)

catch_discover_tests(AllocatorsXXTests
        DISCOVERY_TIMEOUT 30
        PROPERTIES TIMEOUT 60
)