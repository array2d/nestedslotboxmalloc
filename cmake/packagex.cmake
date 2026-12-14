install(TARGETS nestedslotboxmalloc
    EXPORT nestedslotboxmallocTargets
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)

install(DIRECTORY ${CMAKE_CURRENT_LIST_DIR}/../include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

include(CMakePackageConfigHelpers)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/nestedslotboxmallocConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY AnyNewerVersion
)

configure_file(
    "${CMAKE_CURRENT_LIST_DIR}/NestedslotboxmallocConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/nestedslotboxmallocConfig.cmake"
    @ONLY
)

install(EXPORT nestedslotboxmallocTargets
    FILE nestedslotboxmallocTargets.cmake
    NAMESPACE nestedslotboxmalloc::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/nestedslotboxmalloc-${PROJECT_VERSION}
)

install(FILES "${CMAKE_CURRENT_BINARY_DIR}/nestedslotboxmallocConfig.cmake"
              "${CMAKE_CURRENT_BINARY_DIR}/nestedslotboxmallocConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/nestedslotboxmalloc-${PROJECT_VERSION})
