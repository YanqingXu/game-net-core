// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "gamenet/core/net/SocketsOps.h"

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <iostream>
#include <string_view>
#include <thread>

namespace gamenet::test {

// A nonblocking test client can reach its first write before connect finishes.
// Preserve one deadline for connection progress and the entire payload.
inline bool writeProfileBytes(
    net::SocketFd fd, std::string_view bytes, std::chrono::seconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::size_t offset = 0;
    while (offset < bytes.size() && std::chrono::steady_clock::now() < deadline) {
        const auto written = net::sockets::write(
            fd, bytes.data() + offset, bytes.size() - offset);
        if (written > 0) {
            offset += static_cast<std::size_t>(written);
            continue;
        }
        if (written == 0) {
            return false;
        }
        const auto error = net::sockets::lastError();
#ifdef _WIN32
        const bool connecting = error == WSAENOTCONN || error == WSAEALREADY;
#else
        const bool connecting = error == ENOTCONN || error == EALREADY;
#endif
        if (!(offset == 0 && connecting) &&
            !net::sockets::isWouldBlock(error) &&
            !net::sockets::isInProgress(error) &&
            !net::sockets::isInterrupted(error)) {
            std::cerr << "client write failed (" << error << "): "
                      << net::sockets::errorMessage(error) << '\n';
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return offset == bytes.size();
}

}  // namespace gamenet::test
