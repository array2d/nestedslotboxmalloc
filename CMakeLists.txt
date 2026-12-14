cmake_minimum_required(VERSION 3.10)
project(nestedslotboxmalloc VERSION 0.2.0 LANGUAGES C)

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
target_compile_definitions(nestedslotboxmalloc PRIVATE
    $<$<CONFIG:Debug>:ENABLE_LOG>
)

set_target_properties(nestedslotboxmalloc PROPERTIES VERSION ${PROJECT_VERSION} SOVERSION 1)
find_package(Threads REQUIRED)
target_link_libraries(nestedslotboxmalloc PRIVATE Threads::Threads)
enable_testing()
add_subdirectory(tutorial)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/benchmark")
foreach(program IN ITEMS
    02_bench 07_bench_concurrent 08_bench_pure 10_bench_diag 11_bench_shallow
    13_bench_diag2 14_bench_alloc_only 15_bench_dedicated allocator-comparison shared-memory large-shared-memory)
    add_executable(${program} benchmark/${program}.c)
    target_link_libraries(${program} PRIVATE nestedslotboxmalloc Threads::Threads)
endforeach()
target_link_libraries(allocator-comparison PRIVATE ${CMAKE_DL_LIBS})

option(COMPARE_BOOST_INTERPROCESS "Include Boost.Interprocess in the shared memory benchmark" OFF)
if(COMPARE_BOOST_INTERPROCESS)
    enable_language(CXX)
    find_package(Boost REQUIRED)
    target_sources(shared-memory PRIVATE benchmark/boost-interprocess.cpp)
    target_compile_features(shared-memory PRIVATE cxx_std_11)
    target_compile_definitions(shared-memory PRIVATE COMPARE_BOOST_INTERPROCESS)
    target_link_libraries(shared-memory PRIVATE Boost::boost)
endif()

add_executable(12_bench_lock benchmark/12_bench_lock.c)
target_link_libraries(12_bench_lock PRIVATE Threads::Threads)

foreach(program IN ITEMS 02_bench 07_bench_concurrent 08_bench_pure)
    add_test(NAME ${program} COMMAND ${program})
endforeach()

include("${CMAKE_CURRENT_LIST_DIR}/cmake/packagex.cmake")
