// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "gamenet/core/net/SocketsOps.h"
#include "support/TestAssert.h"

#include <chrono>
#include <cstddef>
#include <string_view>
#include <thread>

namespace gamenet::test {

// A completed local write does not guarantee a single, immediately readable
// peer transfer. Use only on the test peer, outside the event loop.
template <typename Read>
void readTestBytes(std::size_t remaining, Read read) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (remaining != 0) {
        GAMENET_TEST_ASSERT(std::chrono::steady_clock::now() < deadline);
        int error = 0;
        const auto count = read(error);
        if (count > 0) {
            const auto size = static_cast<std::size_t>(count);
            GAMENET_TEST_ASSERT(size <= remaining);
            remaining -= size;
            continue;
        }
        GAMENET_TEST_ASSERT(count < 0);
        GAMENET_TEST_ASSERT(
            net::sockets::isWouldBlock(error) || net::sockets::isInterrupted(error));
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

inline void expectTestPayload(net::SocketFd fd, std::string_view expected) {
    readTestBytes(expected.size(), [&](int& error) {
        char bytes[64];
        const auto count = net::sockets::read(fd, bytes, sizeof(bytes));
        if (count < 0) {
            error = net::sockets::lastError();
        } else if (count > 0) {
            const auto size = static_cast<std::size_t>(count);
            GAMENET_TEST_ASSERT(expected.starts_with(std::string_view(bytes, size)));
            expected.remove_prefix(size);
        }
        return count;
    });
    GAMENET_TEST_ASSERT(expected.empty());
}

}  // namespace gamenet::test
