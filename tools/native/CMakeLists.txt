cmake_minimum_required(VERSION 3.20)
project(litch_native LANGUAGES C CXX)
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_package(Threads REQUIRED)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
# Direct CMake users retain the complete target graph. The runner supplies
# its expanded target list to avoid creating unrelated suite targets.
set(LITCH_NATIVE_TARGETS "ALL" CACHE STRING "Native targets to configure, or ALL")
set(LITCH_NATIVE_COMPILER_ENV "" CACHE STRING "Runner compiler environment fingerprint")
option(LITCH_NATIVE_PCH "Use standard C++ headers as a native-test-only PCH" OFF)
function(native_target_requested name result)
    if(LITCH_NATIVE_TARGETS STREQUAL "ALL" OR name IN_LIST LITCH_NATIVE_TARGETS)
        set(${result} TRUE PARENT_SCOPE)
    else()
        set(${result} FALSE PARENT_SCOPE)
    endif()
endfunction()

# Keep this opt-in and private to the host test graph. No project headers,
# forced macros, C sources, engine targets or standalone fixtures use it.
function(native_test_pch target)
    if(LITCH_NATIVE_PCH)
        foreach(header IN ITEMS algorithm array cstdint memory string utility vector)
            target_precompile_headers(${target} PRIVATE
                "$<$<COMPILE_LANGUAGE:CXX>:<${header}$<ANGLE-R>>")
        endforeach()
    endif()
endfunction()
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory("${ROOT}/lib/litch-max" engine EXCLUDE_FROM_ALL)

include(FetchContent)
if(DEFINED ENV{LITCH_ARDUINOJSON_DIR})
    set(json_source "$ENV{LITCH_ARDUINOJSON_DIR}")
else()
    FetchContent_Declare(arduinojson
        URL https://codeload.github.com/bblanchon/ArduinoJson/tar.gz/refs/tags/v6.21.5
        URL_HASH SHA256=27cd4891596fa1a70e35851231958ea2b0719a37d0af110e9e085eb5500be0c3
        SOURCE_SUBDIR unused)
    FetchContent_MakeAvailable(arduinojson)
    set(json_source "${arduinojson_SOURCE_DIR}")
endif()
file(STRINGS "${json_source}/src/ArduinoJson/version.hpp" json_version
     REGEX "^#define ARDUINOJSON_VERSION ")
if(NOT json_version STREQUAL "#define ARDUINOJSON_VERSION \"6.21.5\"")
    message(FATAL_ERROR "Native tests require ArduinoJson 6.21.5")
endif()

# Unity 2.6.1 is host-only. Verify each of its three source files, including
# when a previously downloaded checkout is supplied for an offline build.
if(DEFINED ENV{LITCH_UNITY_DIR})
    set(unity_source "$ENV{LITCH_UNITY_DIR}/src")
else()
    set(unity_source "${CMAKE_BINARY_DIR}/_deps/unity-src")
    file(MAKE_DIRECTORY "${unity_source}")
endif()
function(unity_file name digest)
    set(path "${unity_source}/${name}")
    if(EXISTS "${path}")
        file(SHA256 "${path}" actual)
        if(actual STREQUAL digest)
            return()
        endif()
    endif()
    if(DEFINED ENV{LITCH_UNITY_DIR})
        message(FATAL_ERROR "Unity 2.6.1 source does not match: ${path}")
    endif()
    file(DOWNLOAD "https://raw.githubusercontent.com/ThrowTheSwitch/Unity/v2.6.1/src/${name}"
         "${path}" EXPECTED_HASH "SHA256=${digest}" TLS_VERIFY ON)
endfunction()
unity_file(unity.c b90e735a54cf3b3765ab6caa955d11a1488ee73d9c6152cdc98576c2d17cb871)
unity_file(unity.h 9db174d3c2c6424fd35c0980c5941d124c5ebb0f48e8172f997a2aa9554b64ea)
unity_file(unity_internals.h fcd8b3f6b412ac0ab599547eb8a30b6d7f3f0af77aab31f7a1822a2a8fc9a2b2)

file(GLOB_RECURSE production_sources CONFIGURE_DEPENDS "${ROOT}/src/*.cpp" "${ROOT}/src/*.c")
# Each host suite provides its own entry point.
list(REMOVE_ITEM production_sources "${ROOT}/src/main.cpp")
file(GLOB cortex_sources CONFIGURE_DEPENDS "${ROOT}/lib/cortex/src/*.cpp")
add_library(litch_host STATIC
    ${production_sources} ${cortex_sources} "${unity_source}/unity.c" unity_hooks.c)
target_compile_definitions(litch_host PUBLIC LITCH_NATIVE=1)
target_include_directories(litch_host PUBLIC
    "${ROOT}/include" "${ROOT}/src" "${ROOT}/test/include"
    "${ROOT}/test/test_current_game_log_render_lease/sdk"
    "${ROOT}/lib/cortex/include" "${ROOT}/lib/PCA95x5"
    "${json_source}/src" "${unity_source}")
target_link_libraries(litch_host PUBLIC litch_max::litch_max Threads::Threads)
foreach(source IN LISTS production_sources)
    if(source MATCHES "\\.c$")
        set_source_files_properties("${source}" PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
    endif()
endforeach()
set_source_files_properties("${unity_source}/unity.c" unity_hooks.c
    PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
native_test_pch(litch_host)

set(generator "${CMAKE_CURRENT_SOURCE_DIR}/generate.py")
file(GLOB suite_mains CONFIGURE_DEPENDS "${ROOT}/test/test_*/test_main.cpp")
set(known_targets storage_reformat_fault_matrix)
foreach(source IN LISTS suite_mains)
    get_filename_component(directory "${source}" DIRECTORY)
    get_filename_component(name "${directory}" NAME)
    list(APPEND known_targets "${name}")
endforeach()
if(NOT LITCH_NATIVE_TARGETS STREQUAL "ALL")
    if(NOT LITCH_NATIVE_TARGETS)
        message(FATAL_ERROR "LITCH_NATIVE_TARGETS must contain at least one target")
    endif()
    foreach(name IN LISTS LITCH_NATIVE_TARGETS)
        if(NOT name IN_LIST known_targets)
            message(FATAL_ERROR "Unknown native target: ${name}")
        endif()
    endforeach()
endif()

foreach(kind IN ITEMS native cortex)
    if(kind STREQUAL native)
        set(target test_all_native)
        set(suite_root "${ROOT}/test")
    else()
        set(target test_all_native_cortex)
        set(suite_root "${ROOT}/lib/cortex/tests")
    endif()
    native_target_requested("${target}" requested)
    if(NOT requested)
        continue()
    endif()
    # Rediscover aggregate suites when sources or opt-in markers change.
    file(GLOB suite_inputs CONFIGURE_DEPENDS
        "${suite_root}/test_*/*.cpp" "${suite_root}/test_*/ALL_NATIVE_OPT_IN")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${generator}" ${suite_inputs})
    set(generated "${CMAKE_BINARY_DIR}/generated/${kind}")
    execute_process(COMMAND "${Python3_EXECUTABLE}" "${generator}" "${kind}" "${suite_root}" "${generated}"
                    COMMAND_ERROR_IS_FATAL ANY)
    include("${generated}/sources.cmake")
    add_executable(${target} "${ROOT}/test/${target}/test_main.cpp" ${wrappers})
    target_include_directories(${target} PRIVATE "${generated}")
    target_link_libraries(${target} PRIVATE litch_host)
    native_test_pch(${target})
endforeach()
foreach(source IN LISTS suite_mains)
    get_filename_component(directory "${source}" DIRECTORY)
    get_filename_component(name "${directory}" NAME)
    native_target_requested("${name}" requested)
    if(requested AND NOT TARGET ${name})
        file(GLOB sources CONFIGURE_DEPENDS "${directory}/*.cpp")
        add_executable(${name} EXCLUDE_FROM_ALL ${sources})
        target_link_libraries(${name} PRIVATE litch_host)
    endif()
endforeach()

set(sensor_dir "${ROOT}/lib/SparkFun_Ambient_Light_Sensor_Arduino_Library/src")
if(TARGET test_ambient_light_read_validity_manual)
    target_sources(test_ambient_light_read_validity_manual PRIVATE
        "${sensor_dir}/SparkFun_VEML6030_Ambient_Light_Sensor.cpp"
        "${ROOT}/src/ambient_light_sensors.cpp")
    target_compile_definitions(test_ambient_light_read_validity_manual PRIVATE ARDUINO=1)
    target_include_directories(test_ambient_light_read_validity_manual BEFORE PRIVATE
        "${ROOT}/test/test_ambient_light_read_validity_manual/sdk")
    target_include_directories(test_ambient_light_read_validity_manual PRIVATE "${sensor_dir}")
endif()

# Separate filesystem implementation for the fault matrix's SDK seam.
native_target_requested(storage_reformat_fault_matrix requested)
if(requested)
    add_executable(storage_reformat_fault_matrix EXCLUDE_FROM_ALL
        "${ROOT}/test/test_storage_reformat_recovery/test_main.cpp")
    target_compile_definitions(storage_reformat_fault_matrix PRIVATE LITCH_STORAGE_REFORMAT_FILESYSTEM_TEST=1)
    target_include_directories(storage_reformat_fault_matrix PRIVATE "${ROOT}/test/test_storage_reformat_recovery/sdk")
    target_link_libraries(storage_reformat_fault_matrix PRIVATE litch_host)
endif()
