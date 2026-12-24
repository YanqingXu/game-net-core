# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

set(GAMENET_TEST_RUNTIME_ENVIRONMENT "")
if(MSVC AND GAMENET_ENABLE_ASAN_UBSAN)
    get_filename_component(
        GAMENET_MSVC_ASAN_RUNTIME_DIR
        "${CMAKE_CXX_COMPILER}"
        DIRECTORY
    )
    set(GAMENET_MSVC_ASAN_PATH "${GAMENET_MSVC_ASAN_RUNTIME_DIR};$ENV{PATH}")
    string(REPLACE ";" "\\;" GAMENET_MSVC_ASAN_PATH "${GAMENET_MSVC_ASAN_PATH}")
    set(GAMENET_TEST_RUNTIME_ENVIRONMENT "PATH=${GAMENET_MSVC_ASAN_PATH}")
endif()

function(gamenet_configure_test_runtime test_id)
    if(GAMENET_TEST_RUNTIME_ENVIRONMENT)
        set_tests_properties(
            "${test_id}"
            PROPERTIES ENVIRONMENT "${GAMENET_TEST_RUNTIME_ENVIRONMENT}"
        )
    endif()
endfunction()

function(gamenet_configure_allocation_probe target)
    if(GAMENET_ENABLE_TSAN AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        # Allocation probes supply malloc/free-backed new/delete. Clang's
        # static TSan C++ archive defines the same operators. The shared
        # runtime preserves ELF interposition and malloc/free interception.
        execute_process(
            COMMAND "${CMAKE_CXX_COMPILER}" --print-runtime-dir
            OUTPUT_VARIABLE GAMENET_CLANG_TSAN_RUNTIME_DIR
            OUTPUT_STRIP_TRAILING_WHITESPACE
            COMMAND_ERROR_IS_FATAL ANY
        )
        target_link_options(${target} PRIVATE -shared-libsan)
        set_property(TARGET ${target} APPEND PROPERTY
            BUILD_RPATH "${GAMENET_CLANG_TSAN_RUNTIME_DIR}")
    endif()
endfunction()

function(add_gamenet_test layer module source)
    get_filename_component(test_name "${source}" NAME_WE)
    string(REPLACE "/" "_" module_id "${module}")
    set(test_id "${layer}.${module}.${test_name}")
    string(SHA1 test_hash "${test_id}")
    string(SUBSTRING "${test_hash}" 0 10 test_hash_short)
    set(target "gnt_${layer}_${module_id}_${test_hash_short}")
    set(test_labels ${layer} ${module} ${ARGN})

    add_executable(${target} ${source})
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(${target} PRIVATE GameNet::core)
    if(test_id STREQUAL "contract.tcp_connection.test_tcp_connection_cross_thread_shutdown")
        gamenet_configure_allocation_probe(${target})
    endif()
    add_test(NAME "${test_id}" COMMAND ${target})
    set_tests_properties("${test_id}" PROPERTIES LABELS "${test_labels}")
    gamenet_configure_test_runtime("${test_id}")
endfunction()

function(add_gamenet_component_test layer module component source)
    get_filename_component(test_name "${source}" NAME_WE)
    string(REPLACE "/" "_" module_id "${module}")
    set(test_id "${layer}.${module}.${test_name}")
    string(SHA1 test_hash "${test_id}")
    string(SUBSTRING "${test_hash}" 0 10 test_hash_short)
    set(target "gnt_${layer}_${module_id}_${test_hash_short}")

    add_executable(${target} ${source})
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(${target} PRIVATE ${component})
    add_test(NAME "${test_id}" COMMAND ${target})
    set_tests_properties("${test_id}" PROPERTIES LABELS "${layer};${module};${ARGN}")
    gamenet_configure_test_runtime("${test_id}")
endfunction()

if(GAMENET_ENABLE_KCP)
    add_executable(gamenet_kcp_interop_server integration/kcp/interop_server.cpp)
    target_include_directories(gamenet_kcp_interop_server PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(gamenet_kcp_interop_server PRIVATE GameNet::kcp)
    add_executable(gamenet_kcp_reference integration/kcp/upstream_reference.cc integration/kcp/reference_source.cc)
    gamenet_configure_sanitizers(gamenet_kcp_reference)
    if(WIN32)
        target_link_libraries(gamenet_kcp_reference PRIVATE ws2_32)
    endif()
    add_gamenet_component_test(unit kcp GameNet::kcp ${CMAKE_CURRENT_SOURCE_DIR}/unit/kcp/test_kcp_engine.cpp)
    add_gamenet_component_test(contract kcp GameNet::kcp ${CMAKE_CURRENT_SOURCE_DIR}/contract/kcp/test_kcp_transport.cpp threading lifecycle)
    add_gamenet_component_test(contract kcp GameNet::kcp_transport ${CMAKE_CURRENT_SOURCE_DIR}/contract/kcp/test_kcp_transport_endpoint.cpp threading lifecycle)
    add_gamenet_component_test(integration kcp GameNet::kcp ${CMAKE_CURRENT_SOURCE_DIR}/integration/kcp/test_kcp_reliable.cpp threading lifecycle)
    add_gamenet_component_test(integration kcp "GameNet::kcp_transport;GameNet::game_session;GameNet::game_logic;GameNet::broadcast" ${CMAKE_CURRENT_SOURCE_DIR}/integration/kcp/test_kcp_game_layers.cpp threading lifecycle)
endif()

add_gamenet_component_test(unit rpc GameNet::rpc ${CMAKE_CURRENT_SOURCE_DIR}/unit/rpc/test_rpc_codec.cpp)

if(GAMENET_ENABLE_WEBSOCKET)
    add_gamenet_component_test(unit websocket GameNet::websocket ${CMAKE_CURRENT_SOURCE_DIR}/unit/websocket/test_websocket_codec.cpp)
    add_gamenet_component_test(contract websocket GameNet::websocket ${CMAKE_CURRENT_SOURCE_DIR}/contract/websocket/test_websocket_session.cpp threading lifecycle)
    add_gamenet_component_test(integration websocket GameNet::websocket ${CMAKE_CURRENT_SOURCE_DIR}/integration/websocket/test_websocket_tcp.cpp threading lifecycle)
endif()
add_gamenet_component_test(contract rpc GameNet::rpc ${CMAKE_CURRENT_SOURCE_DIR}/contract/rpc/test_rpc_channel.cpp threading lifecycle)
add_gamenet_component_test(integration rpc GameNet::rpc ${CMAKE_CURRENT_SOURCE_DIR}/integration/rpc/test_rpc_tcp.cpp threading lifecycle)

if(GAMENET_ENABLE_TLS)
    add_gamenet_component_test(unit tls GameNet::tls ${CMAKE_CURRENT_SOURCE_DIR}/unit/tls/test_tls_context.cpp)
    add_gamenet_component_test(contract tls GameNet::tls ${CMAKE_CURRENT_SOURCE_DIR}/contract/tls/test_tls_stream.cpp threading lifecycle)
    add_gamenet_component_test(integration tls GameNet::tls ${CMAKE_CURRENT_SOURCE_DIR}/integration/tls/test_tls_tcp.cpp threading lifecycle)
    add_gamenet_component_test(contract rpc_tls GameNet::rpc_tls ${CMAKE_CURRENT_SOURCE_DIR}/contract/rpc_tls/test_rpc_tls_session.cpp tls threading lifecycle)
    add_gamenet_component_test(integration rpc_tls GameNet::rpc_tls ${CMAKE_CURRENT_SOURCE_DIR}/integration/rpc_tls/test_rpc_tls_tcp.cpp tls threading lifecycle)
endif()
if(GAMENET_ENABLE_TLS AND GAMENET_ENABLE_WEBSOCKET)
    add_executable(gamenet_websocket_tls_echo_server integration/websocket_tls/interop_server.cpp)
    target_include_directories(gamenet_websocket_tls_echo_server PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(gamenet_websocket_tls_echo_server PRIVATE GameNet::websocket_tls)
    add_gamenet_component_test(contract websocket_tls GameNet::websocket_tls ${CMAKE_CURRENT_SOURCE_DIR}/contract/websocket_tls/test_websocket_tls_session.cpp threading lifecycle)
    add_gamenet_component_test(integration websocket_tls GameNet::websocket_tls ${CMAKE_CURRENT_SOURCE_DIR}/integration/websocket_tls/test_websocket_tls_tcp.cpp threading lifecycle)
endif()

add_gamenet_test(unit channel ${CMAKE_CURRENT_SOURCE_DIR}/unit/channel/test_channel.cpp)
add_gamenet_test(unit base ${CMAKE_CURRENT_SOURCE_DIR}/unit/base/test_logger.cpp)
add_gamenet_test(unit buffer ${CMAKE_CURRENT_SOURCE_DIR}/unit/buffer/test_buffer.cpp)
add_gamenet_test(unit net ${CMAKE_CURRENT_SOURCE_DIR}/unit/net/test_inet_address.cpp)
add_gamenet_test(unit socket ${CMAKE_CURRENT_SOURCE_DIR}/unit/socket/test_socket.cpp)
add_gamenet_test(unit acceptor ${CMAKE_CURRENT_SOURCE_DIR}/unit/acceptor/test_acceptor_stop.cpp)
add_gamenet_test(unit connector ${CMAKE_CURRENT_SOURCE_DIR}/unit/connector/test_connector.cpp)
add_gamenet_test(unit metrics ${CMAKE_CURRENT_SOURCE_DIR}/unit/metrics/test_metrics_exporter.cpp)
add_gamenet_test(contract acceptor ${CMAKE_CURRENT_SOURCE_DIR}/contract/acceptor/test_acceptor_contract.cpp threading lifecycle)
add_gamenet_test(contract acceptor ${CMAKE_CURRENT_SOURCE_DIR}/contract/acceptor/test_acceptor_iocp_pool.cpp threading lifecycle)
add_gamenet_test(contract base ${CMAKE_CURRENT_SOURCE_DIR}/contract/base/test_logger_contract.cpp)
add_gamenet_test(contract base ${CMAKE_CURRENT_SOURCE_DIR}/contract/base/test_logger_thread_safety.cpp threading)
add_gamenet_test(contract buffer ${CMAKE_CURRENT_SOURCE_DIR}/contract/buffer/test_buffer_contract.cpp)
add_gamenet_test(contract channel ${CMAKE_CURRENT_SOURCE_DIR}/contract/channel/test_channel_contract.cpp lifecycle)
add_gamenet_test(contract channel ${CMAKE_CURRENT_SOURCE_DIR}/contract/channel/test_channel_active_batch_lifetime.cpp lifecycle)
add_gamenet_test(contract connector ${CMAKE_CURRENT_SOURCE_DIR}/contract/connector/test_connector_contract.cpp threading lifecycle)
add_gamenet_test(contract connector ${CMAKE_CURRENT_SOURCE_DIR}/contract/connector/test_connector_retry_stop.cpp threading lifecycle)
add_gamenet_test(contract connector ${CMAKE_CURRENT_SOURCE_DIR}/contract/connector/test_connector_thread_contract.cpp threading lifecycle)
add_gamenet_test(contract event_loop ${CMAKE_CURRENT_SOURCE_DIR}/contract/event_loop/test_event_loop.cpp threading lifecycle)
add_gamenet_test(contract event_loop ${CMAKE_CURRENT_SOURCE_DIR}/contract/event_loop/test_event_loop_control_saturation.cpp threading lifecycle)
add_gamenet_test(contract event_loop ${CMAKE_CURRENT_SOURCE_DIR}/contract/event_loop/test_event_loop_fair_budget.cpp threading lifecycle)
add_gamenet_test(contract event_loop ${CMAKE_CURRENT_SOURCE_DIR}/contract/event_loop/test_event_loop_lifecycle_hub.cpp threading lifecycle)
add_gamenet_test(contract event_loop ${CMAKE_CURRENT_SOURCE_DIR}/contract/event_loop/test_event_loop_wakeup_coalescing.cpp threading lifecycle)
add_gamenet_test(contract io_engine ${CMAKE_CURRENT_SOURCE_DIR}/contract/io_engine/test_io_engine_poller_adapter.cpp threading lifecycle)
add_gamenet_test(contract io_engine ${CMAKE_CURRENT_SOURCE_DIR}/contract/io_engine/test_readiness_engine.cpp threading lifecycle)
add_gamenet_test(contract io_engine ${CMAKE_CURRENT_SOURCE_DIR}/contract/io_engine/test_completion_engine.cpp threading lifecycle)

add_executable(
    gamenet_cross_backend_tcp_semantics_contract
    ${CMAKE_CURRENT_SOURCE_DIR}/contract/io_engine/test_cross_backend_tcp_semantics.cpp
)
target_include_directories(
    gamenet_cross_backend_tcp_semantics_contract
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(
    gamenet_cross_backend_tcp_semantics_contract
    PRIVATE GameNet::core
)
set(GAMENET_CROSS_BACKEND_TCP_SEMANTICS_LABELS
    contract io_engine threading lifecycle backpressure
)
if(GAMENET_ENABLE_EXPERIMENTAL)
    target_compile_definitions(
        gamenet_cross_backend_tcp_semantics_contract
        PRIVATE GAMENET_TEST_HAS_IO_URING=1
    )
    target_link_libraries(
        gamenet_cross_backend_tcp_semantics_contract
        PRIVATE GameNet::experimental_io_uring
    )
    list(APPEND GAMENET_CROSS_BACKEND_TCP_SEMANTICS_LABELS experimental)
endif()
add_test(
    NAME contract.io_engine.test_cross_backend_tcp_semantics
    COMMAND gamenet_cross_backend_tcp_semantics_contract
)
set_tests_properties(
    contract.io_engine.test_cross_backend_tcp_semantics
    PROPERTIES LABELS "${GAMENET_CROSS_BACKEND_TCP_SEMANTICS_LABELS}"
)
gamenet_configure_test_runtime(
    contract.io_engine.test_cross_backend_tcp_semantics
)

if(GAMENET_ENABLE_EXPERIMENTAL)
    add_executable(
        gamenet_io_uring_contract
        ${CMAKE_CURRENT_SOURCE_DIR}/contract/io_engine/test_io_uring_completion_engine.cpp
    )
    target_include_directories(
        gamenet_io_uring_contract
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(
        gamenet_io_uring_contract
        PRIVATE GameNet::experimental_io_uring
    )
    gamenet_configure_allocation_probe(gamenet_io_uring_contract)
    add_test(
        NAME contract.io_engine.test_io_uring_completion_engine
        COMMAND gamenet_io_uring_contract
    )
    set_tests_properties(
        contract.io_engine.test_io_uring_completion_engine
        PROPERTIES LABELS "contract;io_engine;experimental;threading;lifecycle"
    )
    add_executable(
        gamenet_io_uring_event_loop_pump_contract
        ${CMAKE_CURRENT_SOURCE_DIR}/contract/io_engine/test_io_uring_event_loop_pump.cpp
    )
    target_include_directories(
        gamenet_io_uring_event_loop_pump_contract
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(
        gamenet_io_uring_event_loop_pump_contract
        PRIVATE GameNet::experimental_io_uring
    )
    add_test(
        NAME contract.io_engine.test_io_uring_event_loop_pump
        COMMAND gamenet_io_uring_event_loop_pump_contract
    )
    set_tests_properties(
        contract.io_engine.test_io_uring_event_loop_pump
        PROPERTIES LABELS "contract;io_engine;experimental;threading;lifecycle"
    )
    # Only this executable substitutes the submission syscall. The normal
    # contracts and installed archive keep the uninstrumented Engine.
    add_executable(gamenet_io_uring_zero_progress_probe
        contract/io_engine/test_io_uring_zero_progress_probe.cpp
        ${PROJECT_SOURCE_DIR}/src/experimental/io_uring/IoUringCompletionEngine.cc
        ${PROJECT_SOURCE_DIR}/src/experimental/io_uring/IoUringEventLoopPump.cc
    )
    target_include_directories(gamenet_io_uring_zero_progress_probe PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_compile_definitions(gamenet_io_uring_zero_progress_probe PRIVATE GAMENET_TEST_IO_URING_SUBMIT=1)
    target_link_libraries(gamenet_io_uring_zero_progress_probe PRIVATE GameNet::core)
    add_test(NAME contract.io_engine.test_io_uring_zero_progress_probe
        COMMAND gamenet_io_uring_zero_progress_probe)
    set_tests_properties(contract.io_engine.test_io_uring_zero_progress_probe
        PROPERTIES LABELS "contract;io_engine;experimental;threading;lifecycle;fault_injection" TIMEOUT 10)
    add_executable(
        gamenet_io_uring_tcp_connection_driver_contract
        ${CMAKE_CURRENT_SOURCE_DIR}/contract/io_engine/test_io_uring_tcp_connection_driver.cpp
    )
    target_include_directories(
        gamenet_io_uring_tcp_connection_driver_contract
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(
        gamenet_io_uring_tcp_connection_driver_contract
        PRIVATE GameNet::experimental_io_uring
    )
    add_test(
        NAME contract.io_engine.test_io_uring_tcp_connection_driver
        COMMAND gamenet_io_uring_tcp_connection_driver_contract
    )
    set_tests_properties(
        contract.io_engine.test_io_uring_tcp_connection_driver
        PROPERTIES LABELS "contract;io_engine;experimental;threading;lifecycle"
    )
    add_executable(
        gamenet_io_uring_tcp_connection_hub_contract
        ${CMAKE_CURRENT_SOURCE_DIR}/contract/io_engine/test_io_uring_tcp_connection_hub.cpp
    )
    target_include_directories(
        gamenet_io_uring_tcp_connection_hub_contract
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(
        gamenet_io_uring_tcp_connection_hub_contract
        PRIVATE GameNet::experimental_io_uring
    )
    add_test(
        NAME contract.io_engine.test_io_uring_tcp_connection_hub
        COMMAND gamenet_io_uring_tcp_connection_hub_contract
    )
    set_tests_properties(
        contract.io_engine.test_io_uring_tcp_connection_hub
        PROPERTIES LABELS "contract;io_engine;experimental;threading;lifecycle"
    )
    add_executable(
        gamenet_io_uring_tcp_connection_hub_capacity_contract
        ${CMAKE_CURRENT_SOURCE_DIR}/contract/io_engine/test_io_uring_tcp_connection_hub_capacity.cpp
    )
    target_include_directories(
        gamenet_io_uring_tcp_connection_hub_capacity_contract
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(
        gamenet_io_uring_tcp_connection_hub_capacity_contract
        PRIVATE GameNet::experimental_io_uring
    )
    add_test(
        NAME contract.io_engine.test_io_uring_tcp_connection_hub_capacity
        COMMAND gamenet_io_uring_tcp_connection_hub_capacity_contract
    )
    set_tests_properties(
        contract.io_engine.test_io_uring_tcp_connection_hub_capacity
        PROPERTIES LABELS "contract;io_engine;experimental;threading;lifecycle;capacity"
    )
    add_executable(
        gamenet_io_uring_tcp_listener_contract
        ${CMAKE_CURRENT_SOURCE_DIR}/contract/io_engine/test_io_uring_tcp_listener.cpp
    )
    target_include_directories(
        gamenet_io_uring_tcp_listener_contract
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(
        gamenet_io_uring_tcp_listener_contract
        PRIVATE GameNet::experimental_io_uring
    )
    add_test(
        NAME contract.io_engine.test_io_uring_tcp_listener
        COMMAND gamenet_io_uring_tcp_listener_contract
    )
    set_tests_properties(
        contract.io_engine.test_io_uring_tcp_listener
        PROPERTIES LABELS "contract;io_engine;experimental;threading;lifecycle;capacity"
    )
    add_executable(
        gamenet_io_uring_tcp_connection_adapter_contract
        ${CMAKE_CURRENT_SOURCE_DIR}/contract/io_engine/test_io_uring_tcp_connection_adapter.cpp
    )
    target_include_directories(
        gamenet_io_uring_tcp_connection_adapter_contract
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(
        gamenet_io_uring_tcp_connection_adapter_contract
        PRIVATE GameNet::experimental_io_uring
    )
    add_test(
        NAME contract.io_engine.test_io_uring_tcp_connection_adapter
        COMMAND gamenet_io_uring_tcp_connection_adapter_contract
    )
    set_tests_properties(
        contract.io_engine.test_io_uring_tcp_connection_adapter
        PROPERTIES LABELS "contract;io_engine;experimental;threading;lifecycle;backpressure"
    )
    add_executable(
        gamenet_io_uring_tcp_server_contract
        ${CMAKE_CURRENT_SOURCE_DIR}/contract/io_engine/test_io_uring_tcp_server.cpp
    )
    target_include_directories(
        gamenet_io_uring_tcp_server_contract
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(
        gamenet_io_uring_tcp_server_contract
        PRIVATE GameNet::experimental_io_uring
    )
    add_test(
        NAME contract.io_engine.test_io_uring_tcp_server
        COMMAND gamenet_io_uring_tcp_server_contract
    )
    set_tests_properties(
        contract.io_engine.test_io_uring_tcp_server
        PROPERTIES LABELS "contract;io_engine;experimental;threading;lifecycle"
    )
    add_executable(
        gamenet_io_uring_tcp_multi_owner_server_contract
        ${CMAKE_CURRENT_SOURCE_DIR}/contract/io_engine/test_io_uring_tcp_multi_owner_server.cpp
    )
    target_include_directories(
        gamenet_io_uring_tcp_multi_owner_server_contract
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(
        gamenet_io_uring_tcp_multi_owner_server_contract
        PRIVATE GameNet::experimental_io_uring
    )
    add_test(
        NAME contract.io_engine.test_io_uring_tcp_multi_owner_server
        COMMAND gamenet_io_uring_tcp_multi_owner_server_contract
    )
    set_tests_properties(
        contract.io_engine.test_io_uring_tcp_multi_owner_server
        PROPERTIES LABELS "contract;io_engine;experimental;threading;lifecycle;capacity"
    )
    add_executable(
        gamenet_io_uring_tcp_client_contract
        ${CMAKE_CURRENT_SOURCE_DIR}/contract/io_engine/test_io_uring_tcp_client.cpp
    )
    target_include_directories(
        gamenet_io_uring_tcp_client_contract
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(
        gamenet_io_uring_tcp_client_contract
        PRIVATE GameNet::experimental_io_uring
    )
    add_test(
        NAME contract.io_engine.test_io_uring_tcp_client
        COMMAND gamenet_io_uring_tcp_client_contract
    )
    set_tests_properties(
        contract.io_engine.test_io_uring_tcp_client
        PROPERTIES LABELS "contract;io_engine;experimental;threading;lifecycle"
    )
    add_custom_target(gamenet_io_uring_contracts DEPENDS
        gamenet_io_uring_contract
        gamenet_io_uring_event_loop_pump_contract
        gamenet_io_uring_zero_progress_probe
        gamenet_io_uring_tcp_connection_driver_contract
        gamenet_io_uring_tcp_connection_hub_contract
        gamenet_io_uring_tcp_connection_hub_capacity_contract
        gamenet_io_uring_tcp_listener_contract
        gamenet_io_uring_tcp_connection_adapter_contract
        gamenet_io_uring_tcp_server_contract
        gamenet_io_uring_tcp_multi_owner_server_contract
        gamenet_io_uring_tcp_client_contract
        gamenet_cross_backend_tcp_semantics_contract
    )
endif()
add_gamenet_test(contract event_loop_thread ${CMAKE_CURRENT_SOURCE_DIR}/contract/event_loop_thread/test_event_loop_thread.cpp threading lifecycle)
add_gamenet_test(contract event_loop_thread_pool ${CMAKE_CURRENT_SOURCE_DIR}/contract/event_loop_thread_pool/test_event_loop_thread_pool.cpp threading lifecycle)
add_gamenet_test(contract event_loop_thread_pool ${CMAKE_CURRENT_SOURCE_DIR}/contract/event_loop_thread_pool/test_event_loop_thread_pool_restart_soak.cpp threading lifecycle)
add_gamenet_test(contract net ${CMAKE_CURRENT_SOURCE_DIR}/contract/net/test_inet_address_contract.cpp)
add_gamenet_test(contract metrics ${CMAKE_CURRENT_SOURCE_DIR}/contract/metrics/test_metrics_exporter_contract.cpp threading)
add_gamenet_test(contract poller ${CMAKE_CURRENT_SOURCE_DIR}/contract/poller/test_poller_contract.cpp threading lifecycle)
add_gamenet_test(contract socket ${CMAKE_CURRENT_SOURCE_DIR}/contract/socket/test_socket_contract.cpp)
add_gamenet_test(contract tcp_client ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_client/test_tcp_client_contract.cpp threading lifecycle)
add_gamenet_test(contract tcp_client ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_client/test_tcp_client_reconnect_during_close.cpp threading lifecycle)
add_gamenet_test(contract tcp_client ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_client/test_tcp_client_retry_stop_race.cpp threading lifecycle)
add_gamenet_test(contract tcp_client ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_client/test_tcp_client_retry_stop_soak.cpp threading lifecycle)
add_gamenet_test(contract tcp_client ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_client/test_tcp_client_stop_pending_connect.cpp threading lifecycle)
add_gamenet_test(contract tcp_client ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_client/test_tcp_client_stop_pending_connect_soak.cpp threading lifecycle)
add_gamenet_test(contract tcp_client ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_client/test_tcp_client_cross_thread_stop_pending_connect.cpp threading lifecycle)
add_gamenet_test(contract tcp_client ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_client/test_tcp_client_stop_pending_connect_mixed_timing_soak.cpp threading lifecycle)
add_gamenet_test(contract tcp_client ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_client/test_tcp_client_destroy_pending_connect.cpp threading lifecycle)
add_gamenet_test(contract tcp_client ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_client/test_tcp_client_destroy_active_connection.cpp threading lifecycle)
add_gamenet_test(contract tcp_client ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_client/test_tcp_client_stop_active_connection_mixed_timing_soak.cpp threading lifecycle)
add_gamenet_test(contract tcp_client ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_client/test_tcp_client_cross_thread_disconnect_active.cpp threading lifecycle)
add_gamenet_test(contract tcp_client ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_client/test_tcp_client_repeated_disconnect.cpp threading lifecycle)
add_gamenet_test(contract tcp_client ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_client/test_tcp_client_repeated_stop.cpp threading lifecycle)
add_gamenet_test(contract tcp_client ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_client/test_tcp_client_repeated_connect.cpp threading lifecycle)
add_gamenet_test(contract tcp_client ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_client/test_tcp_client_cross_thread_connect.cpp threading lifecycle)
add_gamenet_test(contract tcp_client ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_client/test_tcp_client_cross_thread_retry_config.cpp threading lifecycle)
add_gamenet_test(contract tcp_client ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_client/test_tcp_client_control_lifetime.cpp threading lifecycle)
add_gamenet_test(contract tcp_client ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_client/test_tcp_client_close_reason.cpp threading lifecycle)
add_gamenet_test(contract tcp_server ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_server/test_tcp_server_contract.cpp threading lifecycle)
add_gamenet_test(contract tcp_server ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_server/test_tcp_server_start_rollback.cpp threading lifecycle)
add_gamenet_test(contract tcp_server ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_server/test_tcp_server_output_memory.cpp threading lifecycle backpressure)
add_gamenet_test(contract tcp_server ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_server/test_tcp_server_stop_active_connections.cpp threading lifecycle)
add_gamenet_test(contract tcp_server ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_server/test_tcp_server_stop_active_write.cpp threading lifecycle)
add_gamenet_test(contract tcp_server ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_server/test_tcp_server_stop_multi_worker.cpp threading lifecycle)
add_gamenet_test(contract tcp_server ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_server/test_tcp_server_stop_worker_active_write_soak.cpp threading lifecycle)
add_gamenet_test(contract tcp_server ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_server/test_tcp_server_stop_from_worker_callback_soak.cpp threading lifecycle)
add_gamenet_test(contract tcp_server ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_server/test_tcp_server_repeated_stop.cpp threading lifecycle)
add_gamenet_test(contract tcp_server ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_server/test_tcp_server_stop_soak.cpp threading lifecycle)
add_gamenet_test(contract tcp_server ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_server/test_tcp_server_saturation_shutdown.cpp threading lifecycle)
add_gamenet_test(contract tcp_server ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_server/test_tcp_server_saturated_destruction.cpp threading lifecycle)
add_gamenet_test(contract tcp_server ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_server/test_tcp_server_saturated_removal.cpp threading lifecycle)
add_gamenet_test(contract tcp_server ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_server/test_tcp_server_establishment_saturation.cpp threading lifecycle)
add_gamenet_test(contract tcp_server ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_server/test_tcp_server_release_handshake.cpp threading lifecycle)
add_gamenet_test(contract tcp_server ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_server/test_tcp_server_authentication_before_establishment.cpp threading lifecycle)
add_gamenet_test(contract tcp_server ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_server/test_tcp_server_immediate_stop_completion.cpp threading lifecycle)
add_gamenet_test(contract timer_queue ${CMAKE_CURRENT_SOURCE_DIR}/contract/timer_queue/test_timer_queue.cpp threading lifecycle)
add_gamenet_test(contract timer_queue ${CMAKE_CURRENT_SOURCE_DIR}/contract/timer_queue/test_deadline_queue.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_lifecycle.cpp lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_socket_options.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_high_water_mark.cpp lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_queue_saturation.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_iocp_sync_error.cpp lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_completion_drain.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_close_exception.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_iocp_segmented_write.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_iocp_partial_write.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_iocp_read_storage.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_close_reason.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_peer_close.cpp lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_peer_reset.cpp lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_repeated_force_close.cpp lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_force_close_queued_output.cpp threading lifecycle backpressure)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_repeated_connect_destroyed.cpp lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_cross_thread_send.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_output_memory_budget.cpp threading backpressure)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_cross_thread_state.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_send_after_close.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_cross_thread_force_close_soak.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_cross_thread_force_close_pending_write.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_cross_thread_shutdown.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_repeated_shutdown.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_force_close_pending_read.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_cross_thread_force_close_pending_read.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_force_close_pending_read_mixed_timing_soak.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_force_close_pending_write_soak.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_force_close_pending_write_mixed_timing_soak.cpp threading lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_shutdown_pending_output.cpp lifecycle)
add_gamenet_test(contract tcp_connection ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_tcp_connection_write_complete_ordering.cpp lifecycle)
add_gamenet_test(integration tcp ${CMAKE_CURRENT_SOURCE_DIR}/integration/tcp/test_tcp_server_client_echo.cpp lifecycle)
add_gamenet_test(integration tcp ${CMAKE_CURRENT_SOURCE_DIR}/integration/tcp/test_iocp_quit_completion_drain.cpp threading lifecycle)
add_gamenet_test(integration tcp ${CMAKE_CURRENT_SOURCE_DIR}/integration/tcp/test_iocp_accept_connect_quit_completion_drain.cpp threading lifecycle)
add_gamenet_test(integration resilience ${CMAKE_CURRENT_SOURCE_DIR}/integration/resilience/test_fault_injection.cpp threading lifecycle fault_injection endurance)
add_gamenet_component_test(contract protocol GameNet::protocol ${CMAKE_CURRENT_SOURCE_DIR}/contract/protocol/test_packet_framer_contract.cpp)
add_gamenet_component_test(contract protocol GameNet::protocol ${CMAKE_CURRENT_SOURCE_DIR}/contract/protocol/test_packet_framer_budget.cpp)
add_gamenet_component_test(contract protocol GameNet::protocol ${CMAKE_CURRENT_SOURCE_DIR}/contract/protocol/test_packet_framer_round_trip_smoke.cpp round-trip-smoke)
if(TARGET gamenet_hp1_packet_framer_view)
    add_executable(
        gamenet_hp1_packet_framer_view_contract
        ${CMAKE_CURRENT_SOURCE_DIR}/contract/protocol/test_packet_framer_view.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/contract/protocol/test_packet_framer_view_receiver.cpp
    )
    target_include_directories(
        gamenet_hp1_packet_framer_view_contract
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(
        gamenet_hp1_packet_framer_view_contract
        PRIVATE gamenet_hp1_packet_framer_view GameNet::core
    )
    add_test(
        NAME contract.protocol.test_packet_framer_view
        COMMAND gamenet_hp1_packet_framer_view_contract
    )
    set_tests_properties(
        contract.protocol.test_packet_framer_view
        PROPERTIES LABELS "contract;protocol;threading;lifecycle;experimental;prestudy"
    )
    gamenet_configure_test_runtime(contract.protocol.test_packet_framer_view)
    add_dependencies(
        gamenet_hp1_packet_framer_view_prestudy
        gamenet_hp1_packet_framer_view_contract
    )
endif()
if(TARGET gamenet_hp2_spsc_mailbox)
    add_executable(
        gamenet_hp2_spsc_mailbox_contract
        ${CMAKE_CURRENT_SOURCE_DIR}/contract/runtime_model/test_spsc_mailbox.cpp
    )
    target_include_directories(
        gamenet_hp2_spsc_mailbox_contract
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(
        gamenet_hp2_spsc_mailbox_contract
        PRIVATE gamenet_hp2_spsc_mailbox
    )
    add_test(
        NAME contract.runtime_model.test_spsc_mailbox
        COMMAND gamenet_hp2_spsc_mailbox_contract
    )
    set_tests_properties(
        contract.runtime_model.test_spsc_mailbox
        PROPERTIES LABELS "contract;runtime_model;threading;backpressure;experimental;prestudy"
    )
    gamenet_configure_test_runtime(contract.runtime_model.test_spsc_mailbox)

    add_executable(
        gamenet_hp2_mailbox_source_contract
        ${CMAKE_CURRENT_SOURCE_DIR}/contract/event_loop/test_event_loop_mailbox_source.cpp
    )
    target_include_directories(
        gamenet_hp2_mailbox_source_contract
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(
        gamenet_hp2_mailbox_source_contract
        PRIVATE gamenet_hp2_spsc_mailbox
    )
    add_test(
        NAME contract.event_loop.test_event_loop_mailbox_source
        COMMAND gamenet_hp2_mailbox_source_contract
    )
    set_tests_properties(
        contract.event_loop.test_event_loop_mailbox_source
        PROPERTIES LABELS "contract;event_loop;threading;lifecycle;backpressure;experimental;prestudy"
    )
    gamenet_configure_test_runtime(contract.event_loop.test_event_loop_mailbox_source)

    add_dependencies(
        gamenet_hp2_spsc_mailbox_prestudy
        gamenet_hp2_spsc_mailbox_contract
        gamenet_hp2_mailbox_source_contract
    )
endif()
if(TARGET gamenet_hp3_epoll_slot_dispatch)
    add_executable(
        gamenet_hp3_epoll_slot_dispatch_contract
        ${CMAKE_CURRENT_SOURCE_DIR}/contract/io_engine/test_epoll_slot_dispatch.cpp
    )
    target_include_directories(
        gamenet_hp3_epoll_slot_dispatch_contract
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(
        gamenet_hp3_epoll_slot_dispatch_contract
        PRIVATE gamenet_hp3_epoll_slot_dispatch
    )
    add_test(
        NAME contract.io_engine.test_epoll_slot_dispatch
        COMMAND gamenet_hp3_epoll_slot_dispatch_contract
    )
    set_tests_properties(
        contract.io_engine.test_epoll_slot_dispatch
        PROPERTIES LABELS "contract;io_engine;threading;lifecycle;experimental;prestudy"
    )
    gamenet_configure_test_runtime(contract.io_engine.test_epoll_slot_dispatch)
    add_dependencies(
        gamenet_hp3_epoll_slot_dispatch_prestudy
        gamenet_hp3_epoll_slot_dispatch_contract
    )
endif()
if(TARGET gamenet_hp4_output_segment_chain)
    add_executable(
        gamenet_hp4_output_segment_chain_contract
        ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_output_segment_chain.cpp
    )
    target_include_directories(
        gamenet_hp4_output_segment_chain_contract
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(
        gamenet_hp4_output_segment_chain_contract
        PRIVATE gamenet_hp4_output_segment_chain
    )
    add_test(
        NAME contract.tcp_connection.test_output_segment_chain
        COMMAND gamenet_hp4_output_segment_chain_contract
    )
    set_tests_properties(
        contract.tcp_connection.test_output_segment_chain
        PROPERTIES LABELS "contract;tcp_connection;threading;lifecycle;backpressure;experimental;prestudy"
    )
    gamenet_configure_test_runtime(contract.tcp_connection.test_output_segment_chain)
    add_dependencies(
        gamenet_hp4_output_segment_chain_prestudy
        gamenet_hp4_output_segment_chain_contract
    )
endif()
if(TARGET gamenet_hp5_credit_lease)
    add_executable(
        gamenet_hp5_credit_lease_contract
        ${CMAKE_CURRENT_SOURCE_DIR}/contract/tcp_connection/test_credit_lease.cpp
    )
    target_include_directories(
        gamenet_hp5_credit_lease_contract
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(
        gamenet_hp5_credit_lease_contract
        PRIVATE gamenet_hp5_credit_lease
    )
    add_test(
        NAME contract.tcp_connection.test_credit_lease
        COMMAND gamenet_hp5_credit_lease_contract
    )
    set_tests_properties(
        contract.tcp_connection.test_credit_lease
        PROPERTIES LABELS "contract;tcp_connection;threading;lifecycle;backpressure;experimental;prestudy"
    )
    gamenet_configure_test_runtime(contract.tcp_connection.test_credit_lease)
    add_dependencies(
        gamenet_hp5_credit_lease_prestudy
        gamenet_hp5_credit_lease_contract
    )
endif()
if(TARGET gamenet_hp6_adaptive_scheduler)
    add_executable(
        gamenet_hp6_adaptive_scheduler_contract
        ${CMAKE_CURRENT_SOURCE_DIR}/contract/event_loop/test_adaptive_phase_scheduler.cpp
    )
    target_include_directories(
        gamenet_hp6_adaptive_scheduler_contract
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(
        gamenet_hp6_adaptive_scheduler_contract
        PRIVATE gamenet_hp6_adaptive_scheduler
    )
    add_test(
        NAME contract.event_loop.test_adaptive_phase_scheduler
        COMMAND gamenet_hp6_adaptive_scheduler_contract
    )
    set_tests_properties(
        contract.event_loop.test_adaptive_phase_scheduler
        PROPERTIES LABELS "contract;event_loop;threading;lifecycle;backpressure;experimental;prestudy"
    )
    gamenet_configure_test_runtime(contract.event_loop.test_adaptive_phase_scheduler)
    add_dependencies(
        gamenet_hp6_adaptive_scheduler_prestudy
        gamenet_hp6_adaptive_scheduler_contract
    )
endif()
add_gamenet_component_test(contract transport GameNet::transport ${CMAKE_CURRENT_SOURCE_DIR}/contract/transport/test_tcp_transport_endpoint_contract.cpp threading lifecycle)
add_gamenet_component_test(contract transport GameNet::transport ${CMAKE_CURRENT_SOURCE_DIR}/contract/transport/test_tcp_transport_endpoint_lifetime.cpp threading lifecycle)
add_gamenet_component_test(contract transport GameNet::transport ${CMAKE_CURRENT_SOURCE_DIR}/contract/transport/test_tcp_transport_endpoint_dispatch.cpp threading lifecycle backpressure)
add_gamenet_component_test(contract runtime_model gamenet_runtime_profile_demo_support ${CMAKE_CURRENT_SOURCE_DIR}/contract/runtime_model/test_network_only_profile.cpp threading lifecycle backpressure)
add_gamenet_component_test(contract runtime_model gamenet_runtime_profile_demo_support ${CMAKE_CURRENT_SOURCE_DIR}/contract/runtime_model/test_network_logic_split_profile.cpp threading lifecycle backpressure)
add_gamenet_component_test(contract runtime_model gamenet_runtime_profile_demo_support ${CMAKE_CURRENT_SOURCE_DIR}/contract/runtime_model/test_dedicated_fixed_tick_profile.cpp threading lifecycle backpressure)
add_gamenet_component_test(contract runtime_model gamenet_runtime_profile_demo_support ${CMAKE_CURRENT_SOURCE_DIR}/contract/runtime_model/test_sharded_hybrid_profile.cpp threading lifecycle backpressure)
add_gamenet_component_test(integration runtime_model gamenet_runtime_profile_demo_support ${CMAKE_CURRENT_SOURCE_DIR}/integration/runtime_model/test_tcp_runtime_profiles.cpp threading lifecycle backpressure)
add_gamenet_component_test(contract game_session GameNet::game_session ${CMAKE_CURRENT_SOURCE_DIR}/contract/game_session/test_session_manager_contract.cpp threading lifecycle)
add_gamenet_component_test(contract game_session GameNet::game_session ${CMAKE_CURRENT_SOURCE_DIR}/contract/game_session/test_session_manager_lifecycle.cpp threading lifecycle)
add_gamenet_component_test(contract game_session GameNet::game_session ${CMAKE_CURRENT_SOURCE_DIR}/contract/game_session/test_session_manager_dispatch.cpp threading lifecycle backpressure)
add_gamenet_component_test(contract game_logic GameNet::game_logic ${CMAKE_CURRENT_SOURCE_DIR}/contract/game_logic/test_logic_loop_contract.cpp threading)
add_gamenet_component_test(contract game_logic GameNet::game_logic ${CMAKE_CURRENT_SOURCE_DIR}/contract/game_logic/test_logic_loop_concurrency.cpp threading lifecycle)
add_gamenet_component_test(contract game_logic GameNet::game_logic ${CMAKE_CURRENT_SOURCE_DIR}/contract/game_logic/test_logic_loop_lifecycle.cpp threading lifecycle)
add_gamenet_component_test(contract game_logic GameNet::game_logic ${CMAKE_CURRENT_SOURCE_DIR}/contract/game_logic/test_logic_loop_binding_generation.cpp threading lifecycle)
add_gamenet_component_test(integration game_pipeline gamenet_pipeline_demo_support ${CMAKE_CURRENT_SOURCE_DIR}/integration/game_pipeline/test_game_server_pipeline.cpp threading lifecycle)
add_gamenet_component_test(integration game_pipeline gamenet_pipeline_demo_support ${CMAKE_CURRENT_SOURCE_DIR}/integration/game_pipeline/test_game_server_pipeline_auth_state.cpp threading lifecycle)
add_gamenet_component_test(integration game_pipeline gamenet_pipeline_demo_support ${CMAKE_CURRENT_SOURCE_DIR}/integration/game_pipeline/test_game_server_pipeline_shutdown.cpp threading lifecycle)
add_gamenet_component_test(integration game_pipeline gamenet_pipeline_demo_support ${CMAKE_CURRENT_SOURCE_DIR}/integration/game_pipeline/test_game_server_pipeline_handoff.cpp threading lifecycle backpressure)
add_gamenet_component_test(integration game_pipeline gamenet_pipeline_demo_support ${CMAKE_CURRENT_SOURCE_DIR}/integration/game_pipeline/test_game_server_pipeline_binding_generation.cpp threading lifecycle backpressure)
add_gamenet_component_test(integration game_pipeline gamenet_pipeline_demo_support ${CMAKE_CURRENT_SOURCE_DIR}/integration/game_pipeline/test_game_server_pipeline_saturation.cpp threading lifecycle backpressure)
add_gamenet_component_test(integration game_pipeline gamenet_pipeline_demo_support ${CMAKE_CURRENT_SOURCE_DIR}/integration/game_pipeline/test_game_server_pipeline_idle_heartbeat.cpp threading lifecycle)
add_gamenet_component_test(contract broadcast GameNet::broadcast ${CMAKE_CURRENT_SOURCE_DIR}/contract/broadcast/test_broadcast_contract.cpp threading backpressure)
add_gamenet_component_test(contract broadcast GameNet::broadcast ${CMAKE_CURRENT_SOURCE_DIR}/contract/broadcast/test_broadcast_rejection_contract.cpp threading backpressure lifecycle)
add_gamenet_component_test(contract broadcast GameNet::broadcast ${CMAKE_CURRENT_SOURCE_DIR}/contract/broadcast/test_broadcast_large_fanout.cpp threading backpressure soak)
add_gamenet_component_test(contract broadcast GameNet::broadcast ${CMAKE_CURRENT_SOURCE_DIR}/contract/broadcast/test_broadcast_outstanding_budget.cpp threading backpressure lifecycle)
add_gamenet_component_test(integration broadcast GameNet::broadcast ${CMAKE_CURRENT_SOURCE_DIR}/integration/broadcast/test_broadcast_tcp_multi_loop.cpp threading transport lifecycle)

add_library(gamenet_metrics_integration_dependencies INTERFACE)
target_link_libraries(
    gamenet_metrics_integration_dependencies
    INTERFACE GameNet::broadcast GameNet::game_logic
)
add_gamenet_component_test(integration metrics gamenet_metrics_integration_dependencies ${CMAKE_CURRENT_SOURCE_DIR}/integration/metrics/test_game_server_metrics_smoke.cpp threading)

if(GAMENET_ENABLE_UDP)
    add_gamenet_component_test(integration udp GameNet::udp ${CMAKE_CURRENT_SOURCE_DIR}/integration/udp/test_udp_peer_stress.cpp threading lifecycle)
    add_gamenet_component_test(contract udp GameNet::udp_transport ${CMAKE_CURRENT_SOURCE_DIR}/contract/udp/test_udp_peer.cpp threading lifecycle)
    add_gamenet_component_test(unit udp GameNet::udp ${CMAKE_CURRENT_SOURCE_DIR}/unit/udp/test_udp_options.cpp)
    add_gamenet_component_test(contract udp GameNet::udp ${CMAKE_CURRENT_SOURCE_DIR}/contract/udp/test_udp_socket.cpp threading lifecycle)
    add_gamenet_component_test(integration udp GameNet::udp ${CMAKE_CURRENT_SOURCE_DIR}/integration/udp/test_udp_stress.cpp threading lifecycle)
endif()
