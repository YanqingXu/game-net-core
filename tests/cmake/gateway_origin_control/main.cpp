// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

// Single-threaded contrast only. No game clients, reactor or acceptance path.
#include <gamenet/core/net/Socket.h>
#include <gamenet/core/net/SocketsOps.h>
#include "support/TestAssert.h"

#include <chrono>
#include <cstdio>
#include <optional>
#include <process.h>
#include <string_view>
#include <thread>

int main(int argc, char** argv) {
    using namespace std::chrono_literals;
    using namespace gamenet::net;
    using Clock = std::chrono::steady_clock;
    GAMENET_TEST_ASSERT(argc == 2);
    std::string_view mode = argv[1];
    const bool delayed = mode.starts_with("late-");
    if (delayed) mode.remove_prefix(5);
    GAMENET_TEST_ASSERT(mode == "startup" || mode == "socket" || mode == "pair" ||
                        (mode == "idle" && !delayed));

    const auto origin = Clock::now();
    std::optional<Socket> first, second;
    for (int tick = 0; tick <= 270; ++tick) {
        std::this_thread::sleep_until(origin + tick * 3s);
        const char* action = "wait";
        if (mode != "idle" && tick == (delayed && mode == "startup" ? 30 : 0)) {
            sockets::ensureInitialized();
            action = "startup";
        }
        if (tick == (delayed ? 30 : 0)) {
            if (mode == "socket") {
                first.emplace(sockets::createNonblockingOrDie(AF_INET));
                action = "socket";
            } else if (mode == "pair") {
                SocketFd pair[2];
                sockets::createSocketPairOrDie(pair);
                first.emplace(pair[0]);
                second.emplace(pair[1]);
                action = "pair";
            }
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-origin);
        std::printf("control %s pid=%d tick=%d us=%lld action=%s sockets=%d\n",
                    argv[1], ::_getpid(), tick, static_cast<long long>(elapsed.count()), action,
                    static_cast<int>(first.has_value()) + static_cast<int>(second.has_value()));
        GAMENET_TEST_ASSERT(std::fflush(stdout) == 0);
        GAMENET_TEST_ASSERT(std::getchar() == '\n');
    }
}
