cmake_minimum_required(VERSION 3.20)
project(arenix VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(ARENIX_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(ARENIX_MINIMAL_STATS "Strip per-allocation stats updates on the inline fast path" OFF)
option(ARENIX_ENABLE_HUGEPAGES "Hint Linux MADV_HUGEPAGE on slabs >= 2 MiB" OFF)
option(ARENIX_DEBUG_POISON "Poison fresh slabs (0xAA) and reclaimed bytes (0xDD)" OFF)
option(ARENIX_BUILD_SHARED "Build shared libarenix_core.so for Python/FFI bindings" OFF)
option(ARENIX_BUILD_TESTS "Build Arenix unit and integration tests" ON)
option(ARENIX_BUILD_TOOLS "Build arenix-stat, arenix-bench, and examples" ON)

add_library(arenix_core STATIC
    src/region.cpp
    src/telemetry.cpp
    src/arenix_c.cpp
    src/perf.cpp
)
add_library(arenix::arenix_core ALIAS arenix_core)

target_include_directories(arenix_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_compile_features(arenix_core PUBLIC cxx_std_20)
target_compile_options(arenix_core PRIVATE
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion
)
set_target_properties(arenix_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(ARENIX_MINIMAL_STATS)
    target_compile_definitions(arenix_core PUBLIC ARENIX_MINIMAL_STATS)
endif()
if(ARENIX_ENABLE_HUGEPAGES)
    target_compile_definitions(arenix_core PUBLIC ARENIX_ENABLE_HUGEPAGES)
endif()
if(ARENIX_DEBUG_POISON)
    target_compile_definitions(arenix_core PUBLIC ARENIX_DEBUG_POISON)
endif()

if(ARENIX_BUILD_SHARED)
    add_library(arenix_core_shared SHARED
        src/region.cpp
        src/telemetry.cpp
        src/arenix_c.cpp
        src/perf.cpp
    )
    set_target_properties(arenix_core_shared PROPERTIES
        OUTPUT_NAME arenix_core
        VERSION ${PROJECT_VERSION}
        SOVERSION 1
    )
    target_include_directories(arenix_core_shared PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    )
    target_compile_features(arenix_core_shared PUBLIC cxx_std_20)
    target_compile_options(arenix_core_shared PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion
    )
    if(ARENIX_MINIMAL_STATS)
        target_compile_definitions(arenix_core_shared PUBLIC ARENIX_MINIMAL_STATS)
    endif()
    if(ARENIX_ENABLE_HUGEPAGES)
        target_compile_definitions(arenix_core_shared PUBLIC ARENIX_ENABLE_HUGEPAGES)
    endif()
    if(ARENIX_DEBUG_POISON)
        target_compile_definitions(arenix_core_shared PUBLIC ARENIX_DEBUG_POISON)
    endif()
endif()

# Optional auto-detected mimalloc / jemalloc baselines (benchmarks only; never required).
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(ARENIX_MIMALLOC QUIET IMPORTED_TARGET mimalloc)
    pkg_check_modules(ARENIX_JEMALLOC QUIET IMPORTED_TARGET jemalloc)
endif()
if(ARENIX_MIMALLOC_FOUND)
    message(STATUS "Arenix bench baseline: mimalloc ${ARENIX_MIMALLOC_VERSION} FOUND")
else()
    message(STATUS "Arenix bench baseline: mimalloc not found (skipped cleanly)")
endif()
if(ARENIX_JEMALLOC_FOUND)
    message(STATUS "Arenix bench baseline: jemalloc ${ARENIX_JEMALLOC_VERSION} FOUND")
else()
    message(STATUS "Arenix bench baseline: jemalloc not found (skipped cleanly)")
endif()

if(ARENIX_BUILD_TOOLS)
    add_executable(arenix-stat
        cli/arenix_stat.cpp
    )
    target_link_libraries(arenix-stat PRIVATE arenix_core)
    target_compile_options(arenix-stat PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
    )

    find_package(Threads REQUIRED)
    add_executable(arenix-bench
        benchmarks/arenix_bench.cpp
    )
    target_link_libraries(arenix-bench PRIVATE arenix_core Threads::Threads)
    if(ARENIX_MIMALLOC_FOUND)
        target_link_libraries(arenix-bench PRIVATE PkgConfig::ARENIX_MIMALLOC)
        target_compile_definitions(arenix-bench PRIVATE ARENIX_HAS_MIMALLOC)
    endif()
    if(ARENIX_JEMALLOC_FOUND)
        target_link_libraries(arenix-bench PRIVATE PkgConfig::ARENIX_JEMALLOC)
        target_compile_definitions(arenix-bench PRIVATE ARENIX_HAS_JEMALLOC)
    endif()
    target_compile_options(arenix-bench PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
    )

    add_executable(arenix_basic_example
        examples/basic_usage.cpp
    )
    target_link_libraries(arenix_basic_example PRIVATE arenix_core)
    target_compile_options(arenix_basic_example PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
    )
endif()

if(ARENIX_BUILD_TESTS)
    find_package(Threads REQUIRED)
    add_executable(arenix_tests
        tests/region_test.cpp
    )
    target_link_libraries(arenix_tests PRIVATE arenix_core Threads::Threads)
    target_compile_options(arenix_tests PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
    )
endif()

if(ARENIX_ENABLE_SANITIZERS)
    foreach(tgt IN ITEMS arenix_core arenix-stat arenix-bench arenix_basic_example arenix_tests)
        if(TARGET ${tgt})
            target_compile_options(${tgt} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
            target_link_options(${tgt} PRIVATE -fsanitize=address,undefined)
        endif()
    endforeach()
endif()

if(ARENIX_BUILD_TESTS)
    enable_testing()
    add_test(NAME region_tests COMMAND arenix_tests)
    if(ARENIX_BUILD_TOOLS)
        add_test(NAME basic_example_smoke COMMAND arenix_basic_example)
        add_test(NAME stat_rejects_bad_workload COMMAND arenix-stat --workload invalid_wl)
        set_tests_properties(stat_rejects_bad_workload PROPERTIES WILL_FAIL TRUE)
        add_test(NAME stat_rejects_bad_policy COMMAND arenix-stat --policy invalid_pol)
        set_tests_properties(stat_rejects_bad_policy PROPERTIES WILL_FAIL TRUE)
        add_test(NAME bench_rejects_bad_workload COMMAND arenix-bench --workload invalid_wl)
        set_tests_properties(bench_rejects_bad_workload PROPERTIES WILL_FAIL TRUE)
        add_test(NAME bench_rejects_bad_policy COMMAND arenix-bench --policy invalid_pol)
        set_tests_properties(bench_rejects_bad_policy PROPERTIES WILL_FAIL TRUE)
        add_test(NAME stat_rejects_bad_allocs COMMAND arenix-stat --allocs abc)
        set_tests_properties(stat_rejects_bad_allocs PROPERTIES WILL_FAIL TRUE)
        add_test(NAME stat_rejects_negative_capacity COMMAND arenix-stat --capacity -5)
        set_tests_properties(stat_rejects_negative_capacity PROPERTIES WILL_FAIL TRUE)
        add_test(NAME stat_rejects_dir_snapshot COMMAND arenix-stat --from /tmp)
        set_tests_properties(stat_rejects_dir_snapshot PROPERTIES WILL_FAIL TRUE)
        add_test(NAME bench_rejects_bad_iters COMMAND arenix-bench --iters abc)
        set_tests_properties(bench_rejects_bad_iters PROPERTIES WILL_FAIL TRUE)
        add_test(NAME bench_rejects_negative_reps COMMAND arenix-bench --reps -1)
        set_tests_properties(bench_rejects_negative_reps PROPERTIES WILL_FAIL TRUE)
    endif()
endif()

# Universal CMake install & export rules (supports find_package(arenix CONFIG REQUIRED))
set(ARENIX_EXPORT_TARGETS arenix_core)
if(ARENIX_BUILD_SHARED)
    list(APPEND ARENIX_EXPORT_TARGETS arenix_core_shared)
endif()
if(ARENIX_BUILD_TOOLS)
    list(APPEND ARENIX_EXPORT_TARGETS arenix-stat arenix-bench)
endif()

install(TARGETS ${ARENIX_EXPORT_TARGETS}
    EXPORT arenixTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

install(DIRECTORY include/arenix
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

install(EXPORT arenixTargets
    FILE arenixTargets.cmake
    NAMESPACE arenix::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/arenix
)

configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/arenixConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/arenixConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/arenix
)

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/arenixConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/arenix.pc.in"
    "${CMAKE_CURRENT_BINARY_DIR}/arenix.pc"
    @ONLY
)

install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/arenix.pc"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
)

install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/arenixConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/arenixConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/arenix
)
