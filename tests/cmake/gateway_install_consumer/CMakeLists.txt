# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20)
project(GameNetGatewayConsumer LANGUAGES CXX)

find_package(GameNetCore CONFIG REQUIRED)

add_executable(gateway_consumer
    main.cpp Gateway.cpp Churn.cpp Soak.cpp Overload.cpp Isolation.cpp Resources.cpp TcpPressure.cpp LogicPressure.cpp
    BroadcastPressure.cpp HandoffPressure.cpp
    ForcedStop.cpp PendingStop.cpp InterruptedStop.cpp)
target_compile_features(gateway_consumer PRIVATE cxx_std_23)
option(GATEWAY_SOAK_STORAGE "Bounded Windows OL5 consumer storage" OFF)
option(GATEWAY_PAGE_PROBE "Windows OL5.1 private page diagnostic only" OFF)
option(GATEWAY_PAGE_PROBE_SHORT "Compress diagnostic waves to two 500 ms ticks" OFF)
if(GATEWAY_PAGE_PROBE_SHORT AND NOT GATEWAY_PAGE_PROBE)
    message(FATAL_ERROR "Only a diagnostic executable can compress the workload")
endif()
option(GATEWAY_ALLOCATION_PROBE "Windows-only OL4.1 diagnostic executable" OFF)
if(GATEWAY_SOAK_STORAGE OR GATEWAY_PAGE_PROBE)
    if(NOT WIN32 OR GATEWAY_ALLOCATION_PROBE)
        message(FATAL_ERROR "OL5.1 settings require Windows without OL4.1 hooks")
    endif()
    if(GATEWAY_SOAK_STORAGE)
        target_sources(gateway_consumer PRIVATE SoakStorage.cpp)
        target_compile_definitions(gateway_consumer PRIVATE GATEWAY_SOAK_STORAGE=1)
    endif()
    if(GATEWAY_PAGE_PROBE)
        target_sources(gateway_consumer PRIVATE PageProbe.cpp)
        target_compile_definitions(gateway_consumer PRIVATE GATEWAY_PAGE_PROBE=1)
        if(GATEWAY_PAGE_PROBE_SHORT)
            target_compile_definitions(gateway_consumer PRIVATE GATEWAY_PAGE_PROBE_SHORT=1)
        endif()
        target_link_libraries(gateway_consumer PRIVATE psapi)
    endif()
endif()
if(GATEWAY_ALLOCATION_PROBE)
    if(NOT WIN32)
        message(FATAL_ERROR "The OL4.1 allocation diagnostic requires Windows")
    endif()
    target_sources(gateway_consumer PRIVATE AllocationProbe.cpp)
    target_compile_definitions(gateway_consumer PRIVATE GATEWAY_ALLOCATION_PROBE=1)
    target_link_libraries(gateway_consumer PRIVATE psapi)
endif()
set_target_properties(gateway_consumer PROPERTIES CXX_EXTENSIONS OFF)
target_link_libraries(gateway_consumer PRIVATE
    GameNet::core GameNet::protocol GameNet::transport
    GameNet::game_session GameNet::game_logic GameNet::broadcast)

enable_testing()
foreach(scenario IN ITEMS owners framing binding idle queued handler management owner plan dispatch
        slow-reader queue-tcp queue-limits broadcast-limits handoff
        drain-empty drain-idle drain-output timeout upgrade pending-stop rebind-stop interrupted)
    add_test(NAME gateway.${scenario} COMMAND gateway_consumer ${scenario})
    set_tests_properties(gateway.${scenario} PROPERTIES TIMEOUT 30 LABELS "gateway;threading;lifecycle")
endforeach()
