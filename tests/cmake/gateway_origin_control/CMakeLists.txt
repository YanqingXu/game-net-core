# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20)
project(GameNetOriginControl LANGUAGES CXX)
if(NOT WIN32)
    message(FATAL_ERROR "CR6.2 auxiliary Windows control only")
endif()
find_package(GameNetCore CONFIG REQUIRED)
add_executable(gateway_origin_control main.cpp)
target_compile_features(gateway_origin_control PRIVATE cxx_std_23)
set_target_properties(gateway_origin_control PROPERTIES CXX_EXTENSIONS OFF)
target_link_libraries(gateway_origin_control PRIVATE GameNet::core)

# Separate negative control. Deliberately no GameNet linkage or socket use.
add_executable(gateway_idle_control idle.cpp)
target_compile_features(gateway_idle_control PRIVATE cxx_std_23)
set_target_properties(gateway_idle_control PROPERTIES CXX_EXTENSIONS OFF)

foreach(control IN ITEMS gateway_origin_control gateway_idle_control)
    target_include_directories(${control} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../..")
    if(MSVC)
        target_compile_options(${control} PRIVATE /utf-8)
    endif()
endforeach()
