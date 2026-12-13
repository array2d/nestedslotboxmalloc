foreach(example IN ITEMS
    01_basic 03_stress 04_multithread 05_multiprocess
    06_multiprocess_multithread 17_data_integrity)
    add_executable(${example} ${example}.c)
    target_link_libraries(${example} PRIVATE nestedslotboxmalloc Threads::Threads)
    add_test(NAME ${example} COMMAND ${example})
endforeach()

add_executable(18_model_check 18_model_check.c)
target_include_directories(18_model_check PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/build/dependencies/include
)
target_link_libraries(18_model_check Threads::Threads)
add_test(NAME 18_model_check COMMAND 18_model_check 4 10000)
set_tests_properties(18_model_check PROPERTIES TIMEOUT 120)
