cmake_minimum_required(VERSION 3.24)
project(zstd_cpp LANGUAGES C CXX)

include(FetchContent)
include(GNUInstallDirs)
FetchContent_Declare(zstd
    GIT_REPOSITORY https://github.com/facebook/zstd.git
    GIT_TAG        v1.6.0 # .github/upstream-check.sh reads and bumps this line
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none # only downloads; added below, where EXCLUDE_FROM_ALL can be given
)
FetchContent_MakeAvailable(zstd)

# The static library only: no programs, tests, dictionary builder or threads (no pthread dependency).
set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_DICTBUILDER OFF CACHE BOOL "" FORCE)
set(ZSTD_MULTITHREAD_SUPPORT OFF CACHE BOOL "" FORCE)
# EXCLUDE_FROM_ALL also drops zstd's own install rules (it has no option for that): ours below put
# zstd where it cannot overwrite a system zstd.
add_subdirectory(${zstd_SOURCE_DIR}/build/cmake ${zstd_BINARY_DIR} EXCLUDE_FROM_ALL)
# The same objects as a library of our own: zstd already exports libzstd_static, and CMake refuses to
# generate when a target is in two export sets.
add_library(zstd_cpp_c STATIC $<TARGET_OBJECTS:libzstd_static>)
set_target_properties(zstd_cpp_c PROPERTIES LINKER_LANGUAGE C)
target_include_directories(zstd_cpp_c PUBLIC
    $<BUILD_INTERFACE:${zstd_SOURCE_DIR}/lib>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/zstd_cpp>)

# C++17 stand-ins for std::expected and std::span (header-only; the header picks std:: when it can).
# SOURCE_SUBDIR points nowhere on purpose: we only need their headers, not their CMake projects.
FetchContent_Declare(tl_expected
    GIT_REPOSITORY https://github.com/TartanLlama/expected.git
    GIT_TAG        v1.3.1
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none)
FetchContent_Declare(span_lite
    GIT_REPOSITORY https://github.com/martinmoene/span-lite.git
    GIT_TAG        v0.11.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none)
FetchContent_MakeAvailable(tl_expected span_lite)

add_library(zstd_cpp INTERFACE)
add_library(zstd_cpp::zstd_cpp ALIAS zstd_cpp) # same name as after find_package
target_include_directories(zstd_cpp INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${tl_expected_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${span_lite_SOURCE_DIR}/include>
    # zstd_cpp/ first: our zstd.h and stand-ins win over other copies in the same prefix
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/zstd_cpp>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(zstd_cpp INTERFACE zstd_cpp_c)
target_compile_features(zstd_cpp INTERFACE cxx_std_17)

# cmake --install, then find_package(zstd_cpp CONFIG) + zstd_cpp::zstd_cpp.
install(FILES include/zstd.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
# zstd's headers and the stand-ins in a subdirectory, so they never overwrite another package's copy of
# the same files (a system zstd installs zstd.h too).
install(FILES ${zstd_SOURCE_DIR}/lib/zstd.h ${zstd_SOURCE_DIR}/lib/zstd_errors.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/zstd_cpp)
install(FILES ${tl_expected_SOURCE_DIR}/include/tl/expected.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/zstd_cpp/tl)
install(FILES ${span_lite_SOURCE_DIR}/include/nonstd/span.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/zstd_cpp/nonstd)
install(TARGETS zstd_cpp zstd_cpp_c EXPORT zstd_cpp-targets)
install(EXPORT zstd_cpp-targets NAMESPACE zstd_cpp:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/zstd_cpp)
install(FILES cmake/zstd_cpp-config.cmake DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/zstd_cpp)

enable_testing()
add_executable(zstd_test test/zstd_test.cpp)
target_link_libraries(zstd_test PRIVATE zstd_cpp)
add_test(NAME zstd_test COMMAND zstd_test)
