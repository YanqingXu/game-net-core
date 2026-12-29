# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

# Optional application manifest for the independent CR6 consumer only.
if(NOT WIN32 OR NOT PROJECT_NAME STREQUAL "GameNetGatewayConsumer")
    message(FATAL_ERROR "CR6 Segment Heap requires the Windows gateway consumer")
endif()
set(cr6_manifest "${CMAKE_CURRENT_LIST_DIR}/cr6-windows-segment.manifest")
cmake_language(DEFER CALL target_sources gateway_consumer PRIVATE "${cr6_manifest}")
