cmake_minimum_required(VERSION 3.20)
project(LatencyBook
    VERSION 1.0.0
    DESCRIPTION "Low-latency limit order book + alpha signal engine with OS internals instrumentation"
    LANGUAGES CXX)

# ---------------------------------------------------------------------------
# Global build configuration
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(LB_BUILD_TESTS "Build GoogleTest unit / concurrency stress tests" ON)
option(LB_BUILD_BENCHMARKS "Build Google Benchmark microbenchmarks" ON)
option(LB_USE_MULTIPROCESS "Build the fork()+POSIX-shared-memory IPC variant" OFF)
option(LB_USE_HUGEPAGES "Enable MAP_HUGETLB huge-page arena (falls back to regular mmap at runtime if unavailable)" ON)
option(LB_WARNINGS_AS_ERRORS "Treat compiler warnings as errors (matches CI)" ON)
option(LB_ENABLE_TSAN "Build with -fsanitize=thread (mutually exclusive with ASan)" OFF)
option(LB_ENABLE_ASAN "Build with -fsanitize=address,undefined" OFF)
option(LB_TRACK_ALLOCATIONS "Enable global operator new/delete allocation counter (debug/verification builds only)" OFF)

# ---------------------------------------------------------------------------
# Compiler warnings / hardening
# ---------------------------------------------------------------------------
add_library(lb_warnings INTERFACE)
target_compile_options(lb_warnings INTERFACE
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
)
if(LB_WARNINGS_AS_ERRORS)
    target_compile_options(lb_warnings INTERFACE -Werror)
endif()

add_library(lb_sanitizers INTERFACE)
if(LB_ENABLE_TSAN AND LB_ENABLE_ASAN)
    message(FATAL_ERROR "LB_ENABLE_TSAN and LB_ENABLE_ASAN are mutually exclusive")
endif()
if(LB_ENABLE_TSAN)
    target_compile_options(lb_sanitizers INTERFACE -fsanitize=thread -g -O1)
    target_link_options(lb_sanitizers INTERFACE -fsanitize=thread)
endif()
if(LB_ENABLE_ASAN)
    target_compile_options(lb_sanitizers INTERFACE -fsanitize=address,undefined -g -O1)
    target_link_options(lb_sanitizers INTERFACE -fsanitize=address,undefined)
endif()

# ---------------------------------------------------------------------------
# Feature flags -> preprocessor definitions
# ---------------------------------------------------------------------------
add_library(lb_config INTERFACE)
if(LB_USE_MULTIPROCESS)
    target_compile_definitions(lb_config INTERFACE USE_MULTIPROCESS)
endif()
if(LB_USE_HUGEPAGES)
    target_compile_definitions(lb_config INTERFACE LB_HUGEPAGES_ENABLED)
endif()
if(LB_TRACK_ALLOCATIONS)
    target_compile_definitions(lb_config INTERFACE LB_TRACK_ALLOCATIONS)
endif()

find_package(Threads REQUIRED)

# libnuma is optional: NUMA section degrades gracefully without it.
find_library(LB_NUMA_LIB numa)
find_path(LB_NUMA_INCLUDE numa.h)
if(LB_NUMA_LIB AND LB_NUMA_INCLUDE)
    add_library(lb_numa INTERFACE)
    target_link_libraries(lb_numa INTERFACE ${LB_NUMA_LIB})
    target_compile_definitions(lb_numa INTERFACE LB_HAVE_LIBNUMA)
    message(STATUS "LatencyBook: libnuma found, NUMA topology reporting enabled")
else()
    add_library(lb_numa INTERFACE)
    message(STATUS "LatencyBook: libnuma NOT found, NUMA section will report 'unavailable' at runtime")
endif()

# ---------------------------------------------------------------------------
# Core library
# ---------------------------------------------------------------------------
set(LB_CORE_SOURCES
    src/orderbook/OrderBook.cpp
    src/feed/FeedHandler.cpp
    src/feed/SyntheticGenerator.cpp
    src/alpha/OrderFlowImbalance.cpp
    src/alpha/BookImbalance.cpp
    src/alpha/MicropriceMomentum.cpp
    src/os/ThreadAffinity.cpp
    src/os/RealtimeSched.cpp
    src/os/HugePageArena.cpp
    src/os/NumaInfo.cpp
    src/latency/TscClock.cpp
    src/latency/LatencyRecorder.cpp
    src/oms/RiskEngine.cpp
    src/oms/SimulatedExchange.cpp
    src/backtest/BacktestHarness.cpp
    src/util/AllocationCounter.cpp
)

if(LB_USE_MULTIPROCESS)
    list(APPEND LB_CORE_SOURCES src/multiprocess/SharedMemoryIpc.cpp)
endif()

add_library(latencybook_core STATIC ${LB_CORE_SOURCES})
target_include_directories(latencybook_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_link_libraries(latencybook_core PUBLIC Threads::Threads lb_numa
    PRIVATE lb_warnings lb_config lb_sanitizers rt)

# ---------------------------------------------------------------------------
# Demo / driver executable
# ---------------------------------------------------------------------------
add_executable(latencybook_demo src/main.cpp)
target_link_libraries(latencybook_demo PRIVATE latencybook_core lb_warnings lb_config lb_sanitizers)

# ---------------------------------------------------------------------------
# Tests (GoogleTest, fetched only if requested)
# ---------------------------------------------------------------------------
if(LB_BUILD_TESTS)
    include(FetchContent)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG        v1.15.2
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(googletest)
    enable_testing()
    add_subdirectory(tests)
endif()

# ---------------------------------------------------------------------------
# Benchmarks (Google Benchmark, fetched only if requested)
# ---------------------------------------------------------------------------
if(LB_BUILD_BENCHMARKS)
    include(FetchContent)
    set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
    set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
    set(BENCHMARK_ENABLE_WERROR OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        googlebenchmark
        GIT_REPOSITORY https://github.com/google/benchmark.git
        GIT_TAG        v1.9.1
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(googlebenchmark)
    add_subdirectory(benchmarks)
endif()

message(STATUS "LatencyBook configuration summary:")
message(STATUS "  LB_BUILD_TESTS         = ${LB_BUILD_TESTS}")
message(STATUS "  LB_BUILD_BENCHMARKS    = ${LB_BUILD_BENCHMARKS}")
message(STATUS "  LB_USE_MULTIPROCESS    = ${LB_USE_MULTIPROCESS}")
message(STATUS "  LB_USE_HUGEPAGES       = ${LB_USE_HUGEPAGES}")
message(STATUS "  LB_WARNINGS_AS_ERRORS  = ${LB_WARNINGS_AS_ERRORS}")
message(STATUS "  LB_ENABLE_TSAN         = ${LB_ENABLE_TSAN}")
message(STATUS "  LB_ENABLE_ASAN         = ${LB_ENABLE_ASAN}")
message(STATUS "  LB_TRACK_ALLOCATIONS   = ${LB_TRACK_ALLOCATIONS}")
