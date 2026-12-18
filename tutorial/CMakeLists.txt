set(examples 01_basic)
if(NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE STREQUAL "64")
    list(APPEND examples 03_stress 04_multithread 05_multiprocess
         06_multiprocess_multithread 17_data_integrity)
endif()

foreach(example IN LISTS examples)
    add_executable(${example} ${example}.c)
    target_link_libraries(${example} PRIVATE nestedslotboxmalloc Threads::Threads)
    add_test(NAME ${example} COMMAND ${example})
endforeach()

function(add_model_check slots record_index_type)
    set(model 18_model_check_${slots}_${record_index_type})
    if(slots STREQUAL NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE AND record_index_type STREQUAL NESTEDSLOTBOXMALLOC_RECORD_INDEX_TYPE)
        set(model 18_model_check)
    endif()
    add_executable(${model} 18_model_check.c)
    target_compile_definitions(${model} PRIVATE
        $<$<BOOL:${NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM}>:NESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM>
        NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE=${slots}
        NESTEDSLOTBOXMALLOC_RECORD_INDEX_TYPE=${record_index_type}
    )
    target_include_directories(${model} PRIVATE
        ${PROJECT_SOURCE_DIR}/include
        ${PROJECT_SOURCE_DIR}/build/dependencies/include
    )
    target_link_libraries(${model} PRIVATE Threads::Threads)
    add_test(NAME ${model} COMMAND ${model} 4 10000)
    set_tests_properties(${model} PROPERTIES TIMEOUT 120)
endfunction()

foreach(slots IN ITEMS 16 32 64 128 256 512 1024)
    add_model_check(${slots} int32_t)
    add_model_check(${slots} int64_t)
endforeach()
