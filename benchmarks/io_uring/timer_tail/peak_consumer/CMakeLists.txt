# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20)
project(GameNetLinuxTimerPeak LANGUAGES CXX)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_BUILD_TYPE STREQUAL "Release")
    message(FATAL_ERROR "The peak observer requires Linux Release")
endif()

find_package(GameNetCore 0.3.1 EXACT CONFIG REQUIRED)
get_target_property(core_configs GameNet::core IMPORTED_CONFIGURATIONS)
if(NOT "RELEASE" IN_LIST core_configs)
    message(FATAL_ERROR "The peak observer requires an installed Core Release target")
endif()

add_executable(gamenet_core_timer_peak ../../../core/main.cpp)
target_compile_features(gamenet_core_timer_peak PRIVATE cxx_std_23)
set_target_properties(gamenet_core_timer_peak PROPERTIES CXX_EXTENSIONS OFF)
target_compile_definitions(gamenet_core_timer_peak PRIVATE
    GAMENET_TIMER_PEAK_OBSERVER GAMENET_BENCHMARK_BUILD_TYPE="Release")
target_link_libraries(gamenet_core_timer_peak PRIVATE GameNet::core)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/installed-core.txt"
    CONTENT "$<TARGET_FILE:GameNet::core>\n")
