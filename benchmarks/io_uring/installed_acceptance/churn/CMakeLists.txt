# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20)
project(GameNetHubChurn LANGUAGES CXX)

find_package(GameNetCore CONFIG REQUIRED COMPONENTS experimental_io_uring)
option(GAMENET_HUB_DIAGNOSTIC "Enable bounded temporary Hub retirement diagnostics" OFF)
add_executable(hub_churn ../../listener_comparison.cpp)
target_link_libraries(hub_churn PRIVATE GameNet::experimental_io_uring)
target_compile_definitions(hub_churn PRIVATE GAMENET_BENCHMARK_BUILD_TYPE="$<CONFIG>")
target_compile_definitions(hub_churn PRIVATE GAMENET_HUB_DIAGNOSTIC=$<BOOL:${GAMENET_HUB_DIAGNOSTIC}>)
set_target_properties(hub_churn PROPERTIES CXX_EXTENSIONS OFF)
