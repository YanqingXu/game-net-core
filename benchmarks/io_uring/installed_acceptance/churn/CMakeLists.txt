# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20)
project(GameNetHubChurn LANGUAGES CXX)

find_package(GameNetCore CONFIG REQUIRED COMPONENTS experimental_io_uring)
add_executable(hub_churn ../../listener_comparison.cpp)
target_link_libraries(hub_churn PRIVATE GameNet::experimental_io_uring)
target_compile_definitions(hub_churn PRIVATE GAMENET_BENCHMARK_BUILD_TYPE="$<CONFIG>")
set_target_properties(hub_churn PROPERTIES CXX_EXTENSIONS OFF)
