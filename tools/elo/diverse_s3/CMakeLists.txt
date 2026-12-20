cmake_minimum_required(VERSION 3.20)
project(diverse_s3_panel LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Threads REQUIRED)

# Compile the same native firmware adapters with the UCI owner's flags.
add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../../uci" uci EXCLUDE_FROM_ALL)
get_target_property(worker_sources litch_uci SOURCES)
list(FILTER worker_sources EXCLUDE REGEX "(^|/)(uci_main|hint_benchmark|engine_benchmark)\\.cpp$")
add_library(panel_worker_sources OBJECT ${worker_sources})
target_include_directories(panel_worker_sources PUBLIC
  "$<TARGET_PROPERTY:litch_uci,INCLUDE_DIRECTORIES>" "${CMAKE_CURRENT_LIST_DIR}/../../../lib/litch-max/src")
target_compile_definitions(panel_worker_sources PUBLIC "$<TARGET_PROPERTY:litch_uci,COMPILE_DEFINITIONS>")
target_link_libraries(panel_worker_sources PUBLIC litch_max::litch_max Threads::Threads)
add_executable(diverse_s3_panel main.cpp)
target_link_libraries(diverse_s3_panel PRIVATE panel_worker_sources)
add_executable(historical_s3_replay historical.cpp "${CMAKE_CURRENT_LIST_DIR}/../../../src/engine_benchmark.cpp")
target_link_libraries(historical_s3_replay PRIVATE panel_worker_sources)
