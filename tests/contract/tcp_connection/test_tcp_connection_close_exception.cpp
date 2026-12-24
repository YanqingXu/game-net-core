// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "gamenet/core/net/EventLoop.h"
#include "gamenet/core/net/TcpConnection.h"

#include "support/LoopTest.h"
#include "support/TcpConnectionHarness.h"
#include "support/TestAssert.h"

#include <chrono>
#include <stdexcept>

using namespace std::chrono_literals;

int main() {
    using namespace gamenet::net;
    EventLoop loop(EventLoopOptions{.maxLifecycleNodes = 1});
    gamenet::test::ConnectedSocketPair firstPair;
    gamenet::test::ConnectedSocketPair secondPair;
    auto first = gamenet::test::makeTcpConnection(loop, firstPair, "throw");
    auto second = gamenet::test::makeTcpConnection(loop, secondPair, "detach-then-throw");
    int closed = 0;
    int reported = 0;
    int disconnected = 0;
    for (const auto& connection : {first, second}) {
        connection->setCallbackExceptionHandler([&](const auto&, const auto& error) {
            GAMENET_TEST_ASSERT(loop.isInLoopThread());
            GAMENET_TEST_ASSERT(error.source == TcpConnectionCallbackSource::Close);
            ++reported;
        });
        connection->setConnectionCallback([&](const auto& conn) {
            if (conn->disconnected()) {
                ++disconnected;
            }
        });
        connection->setCloseCallback([&](const auto& conn) {
            GAMENET_TEST_ASSERT(conn->socketClosed());
            GAMENET_TEST_ASSERT(conn->closePhase() == TcpConnectionClosePhase::Closed);
            GAMENET_TEST_ASSERT(loop.attachedLifecycleNodeCount() == 1);
            ++closed;
            if (conn == second) {
                conn->connectDestroyed();
            }
            loop.queueInLoop([&] {
                GAMENET_TEST_ASSERT(loop.attachedLifecycleNodeCount() == 0);
                GAMENET_TEST_ASSERT(reported == closed);
                if (closed == 1) {
                    // Retain first while reusing its lifecycle slot.
                    second->connectEstablished();
                    first->connectDestroyed();
                    GAMENET_TEST_ASSERT(loop.attachedLifecycleNodeCount() == 1);
                    second->forceClose();
                } else {
                    loop.quit();
                }
            });
            throw std::runtime_error("injected terminal observer exception");
        });
    }
    loop.runAfter(0ms, [&] {
        first->connectEstablished();
        first->forceClose();
    });
    gamenet::test::runLoopWithTimeout(loop, 3s, "terminal observer cleanup stalled");
    GAMENET_TEST_ASSERT(closed == 2);
    GAMENET_TEST_ASSERT(reported == 2);
    GAMENET_TEST_ASSERT(disconnected == 2);
    GAMENET_TEST_ASSERT(loop.attachedLifecycleNodeCount() == 0);
}
