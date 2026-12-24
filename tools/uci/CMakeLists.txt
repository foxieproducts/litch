cmake_minimum_required(VERSION 3.20)
project(litch_uci LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)

set(BUILD_TESTING OFF CACHE BOOL "Engine tests run in their standalone owner" FORCE)
add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../../lib/litch-max" "litch-max")
find_package(Python3 REQUIRED COMPONENTS Interpreter)
execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/../idf6/verify_litch_max.py"
                "${CMAKE_CURRENT_LIST_DIR}/../.." COMMAND_ERROR_IS_FATAL ANY)

add_executable(litch_uci
  uci_main.cpp
  hint_benchmark.cpp
  ${CMAKE_CURRENT_LIST_DIR}/../../src/async_think_worker.cpp
  ${CMAKE_CURRENT_LIST_DIR}/../../lib/cortex/src/logger.cpp
  ${CMAKE_CURRENT_LIST_DIR}/../../lib/cortex/src/millis.cpp
  ${CMAKE_CURRENT_LIST_DIR}/../../src/chess_strings.cpp
  ${CMAKE_CURRENT_LIST_DIR}/../../src/game_persistence_coordinator_vs_cpu_helpers.cpp
  ${CMAKE_CURRENT_LIST_DIR}/../../src/vs_cpu_rng.cpp
  ${CMAKE_CURRENT_LIST_DIR}/../../src/litch_max_engine_classic.cpp
  ${CMAKE_CURRENT_LIST_DIR}/../../src/litch_max_engine.cpp
  ${CMAKE_CURRENT_LIST_DIR}/../../src/litch_max_engine_benchmark.cpp
  ${CMAKE_CURRENT_LIST_DIR}/../../src/engine_benchmark.cpp
  ${CMAKE_CURRENT_LIST_DIR}/../../src/litch_max_engine_duck.cpp
  ${CMAKE_CURRENT_LIST_DIR}/../../src/litch_max_engine_uci_move.cpp
  ${CMAKE_CURRENT_LIST_DIR}/../../src/progress_watchdog.cpp
  ${CMAKE_CURRENT_LIST_DIR}/../../src/progress_watchdog_platform.cpp
  ${CMAKE_CURRENT_LIST_DIR}/../../src/crash_record.cpp
)

target_include_directories(litch_uci PRIVATE
  ${CMAKE_CURRENT_LIST_DIR}/../../include
  ${CMAKE_CURRENT_LIST_DIR}/../../lib/cortex/include
  ${CMAKE_CURRENT_LIST_DIR}/../../lib/cortex/src
)

target_link_libraries(litch_uci PRIVATE litch_max::litch_max Threads::Threads)

option(LITCH_CLASSIC_NNUE "Use the production NNUE backend for Classic" OFF)
option(LITCH_CLASSIC_RUST_SEARCH "Use the C++ port of ESP32 Rust Chess for iterative Classic search" OFF)
option(LITCH_CLASSIC_MATE_THREAT "Verify immediate mate threats near the Rust search root" OFF)
option(LITCH_CLASSIC_SEARCH_1_1 "Guide NNUE conversion in queen/rook against bare king" OFF)
option(LITCH_CLASSIC_REVERSE_FUTILITY "Test shallow reverse futility in NNUE scout searches" OFF)
option(LITCH_CLASSIC_QUICK_LEVELS "Use the experimental quick Classic CPU levels" OFF)
set(LITCH_CLASSIC_LEVEL11_MS 60000 CACHE STRING "Classic level 11 wall target (30000 or 60000 ms)")
target_compile_definitions(litch_uci PRIVATE
  LITCH_CLASSIC_NNUE=$<BOOL:${LITCH_CLASSIC_NNUE}>
  LITCH_CLASSIC_RUST_SEARCH=$<BOOL:${LITCH_CLASSIC_RUST_SEARCH}>
  LITCH_CLASSIC_MATE_THREAT=$<BOOL:${LITCH_CLASSIC_MATE_THREAT}>
  LITCH_CLASSIC_SEARCH_1_1=$<BOOL:${LITCH_CLASSIC_SEARCH_1_1}>
  LITCH_CLASSIC_REVERSE_FUTILITY=$<BOOL:${LITCH_CLASSIC_REVERSE_FUTILITY}>
  LITCH_CLASSIC_QUICK_LEVELS=$<BOOL:${LITCH_CLASSIC_QUICK_LEVELS}>
  LITCH_CLASSIC_LEVEL11_MS=${LITCH_CLASSIC_LEVEL11_MS})

option(LITCH_HINT_SAMPLE_PLAYER "Use go nodes to replay a cold five-second Classic Hint at measured S3 work" OFF)
if(LITCH_HINT_SAMPLE_PLAYER)
  target_sources(litch_uci PRIVATE hint_work_player.cpp)
  target_compile_definitions(litch_uci PRIVATE LITCH_HINT_SAMPLE_PLAYER=1)
endif()

option(LITCH_DUCK_COACH_DRIVER "Build the persistent offline Duck Coach driver" OFF)
if(LITCH_DUCK_COACH_DRIVER)
  target_sources(litch_uci PRIVATE duck_coach_driver.cpp)
  target_compile_definitions(litch_uci PRIVATE LITCH_DUCK_COACH_DRIVER=1)
endif()
