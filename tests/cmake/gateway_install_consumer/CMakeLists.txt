# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20)
project(GameNetGatewayConsumer LANGUAGES CXX)

find_package(GameNetCore CONFIG REQUIRED)

add_executable(gateway_consumer
    main.cpp Gateway.cpp TcpPressure.cpp LogicPressure.cpp
    BroadcastPressure.cpp HandoffPressure.cpp
    ForcedStop.cpp PendingStop.cpp InterruptedStop.cpp)
target_compile_features(gateway_consumer PRIVATE cxx_std_23)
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
