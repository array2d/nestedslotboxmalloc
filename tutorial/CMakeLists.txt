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

foreach(slots IN ITEMS 16 32 64 128 256 512 1024)
    set(model 18_model_check_${slots})
    if(slots STREQUAL NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE)
        set(model 18_model_check)
    endif()
    add_executable(${model} 18_model_check.c)
    target_compile_definitions(${model} PRIVATE NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE=${slots})
    target_include_directories(${model} PRIVATE
        ${PROJECT_SOURCE_DIR}/include
        ${PROJECT_SOURCE_DIR}/build/dependencies/include
    )
    target_link_libraries(${model} PRIVATE Threads::Threads)
    add_test(NAME ${model} COMMAND ${model} 4 10000)
    set_tests_properties(${model} PROPERTIES TIMEOUT 120)
endforeach()
