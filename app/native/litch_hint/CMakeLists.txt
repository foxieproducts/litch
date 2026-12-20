cmake_minimum_required(VERSION 3.20)
project(litch_hint LANGUAGES C CXX)

get_filename_component(LITCH_HINT_REPOSITORY "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(LITCH_HINT_ENGINE_SOURCE "${LITCH_HINT_REPOSITORY}/lib/litch-max")
option(LITCH_HINT_SHARED "Build a loadable native library (Android/Dart FFI)" OFF)
option(LITCH_HINT_BUILD_TESTS "Build native lifecycle and policy regression tests" OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
# The unchanged embedded engine retains its own default resource configuration.
set(BUILD_TESTING OFF)
if(NOT TARGET litch_max)
    add_subdirectory("${LITCH_HINT_ENGINE_SOURCE}" "${CMAKE_CURRENT_BINARY_DIR}/engine")
endif()
# Only the companion links the opt-in mobile recursion allowance. PUBLIC keeps
# the SearchConfig layout consistent with every consumer of this engine target.
target_compile_definitions(litch_max PUBLIC LITCH_MAX_MOBILE_RECURSION=1)
find_package(Threads REQUIRED)
if(LITCH_HINT_SHARED)
    add_library(litch_hint SHARED litch_hint.cpp)
    target_compile_definitions(litch_hint PUBLIC LITCH_HINT_SHARED=1)
else()
    add_library(litch_hint STATIC litch_hint.cpp)
endif()
target_compile_features(litch_hint PUBLIC cxx_std_17)
target_compile_definitions(litch_hint PRIVATE LITCH_HINT_BUILD=1
    LITCH_CLASSIC_NNUE=1 LITCH_CLASSIC_SEARCH_1_1=1 LITCH_CLASSIC_REVERSE_FUTILITY=1
    LITCH_CLASSIC_RUST_SEARCH=1 LITCH_CLASSIC_MATE_THREAT=1 LITCH_CLASSIC_QUICK_LEVELS=1)
target_include_directories(litch_hint PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${LITCH_HINT_REPOSITORY}/include" "${LITCH_HINT_ENGINE_SOURCE}/src")
target_link_libraries(litch_hint PRIVATE litch_max::litch_max Threads::Threads)
set_target_properties(litch_hint PROPERTIES CXX_EXTENSIONS OFF CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES)
if(LITCH_HINT_BUILD_TESTS)
    enable_testing()
    add_executable(test_litch_hint tests/test_litch_hint.cpp)
    target_compile_features(test_litch_hint PRIVATE cxx_std_17)
    target_include_directories(test_litch_hint PRIVATE "${LITCH_HINT_REPOSITORY}/include" "${LITCH_HINT_ENGINE_SOURCE}/src")
    target_compile_definitions(test_litch_hint PRIVATE LITCH_CLASSIC_QUICK_LEVELS=1)
    target_link_libraries(test_litch_hint PRIVATE litch_hint litch_max::litch_max Threads::Threads)
    add_test(NAME litch_hint_lifecycle COMMAND test_litch_hint)
    set_tests_properties(litch_hint_lifecycle PROPERTIES TIMEOUT 30)
endif()
