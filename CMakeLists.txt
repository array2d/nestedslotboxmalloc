cmake_minimum_required(VERSION 3.10)
project(nestedslotboxmalloc VERSION 0.2.1 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

include(GNUInstallDirs)

add_library(nestedslotboxmalloc SHARED
    src/nestedslotboxmalloc.c
)
target_include_directories(nestedslotboxmalloc
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/build/dependencies/include
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
option(NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM "Count live objects by level and slot length" OFF)
set(NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE 64 CACHE STRING "Number of equal slots in each box")
set(NESTEDSLOTBOXMALLOC_RECORD_INDEX_TYPE int32_t CACHE STRING "Signed record index type")
set_property(CACHE NESTEDSLOTBOXMALLOC_RECORD_INDEX_TYPE PROPERTY STRINGS int32_t int64_t)
target_compile_definitions(nestedslotboxmalloc
    PUBLIC $<$<BOOL:${NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM}>:NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM>
    PUBLIC NESTEDSLOTBOXMALLOC_RECORD_INDEX_TYPE=${NESTEDSLOTBOXMALLOC_RECORD_INDEX_TYPE}
    PUBLIC NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE=${NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE}
    PRIVATE $<$<CONFIG:Debug>:ENABLE_LOG>
)

set_target_properties(nestedslotboxmalloc PROPERTIES VERSION ${PROJECT_VERSION} SOVERSION 2)
find_package(Threads REQUIRED)
target_link_libraries(nestedslotboxmalloc PRIVATE Threads::Threads)
enable_testing()
add_subdirectory(tutorial)

include("${CMAKE_CURRENT_LIST_DIR}/cmake/packagex.cmake")

if(NOT NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE STREQUAL "64")
    return()
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/benchmark")
foreach(program IN ITEMS
    02_bench 07_bench_concurrent 08_bench_pure 10_bench_diag 11_bench_shallow
    13_bench_diag2 14_bench_alloc_only 15_bench_dedicated large-shared-memory)
    add_executable(${program} benchmark/diagnostics/nestedslotboxmalloc/${program}.c)
    target_link_libraries(${program} PRIVATE nestedslotboxmalloc Threads::Threads)
endforeach()
add_executable(12_bench_lock benchmark/diagnostics/pthread-mutex/12_bench_lock.c)
target_link_libraries(12_bench_lock PRIVATE Threads::Threads)

foreach(program IN ITEMS 02_bench 07_bench_concurrent 08_bench_pure)
    add_test(NAME ${program} COMMAND ${program})
endforeach()
