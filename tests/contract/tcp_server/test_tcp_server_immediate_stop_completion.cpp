// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "gamenet/core/net/EventLoop.h"
#include "gamenet/core/net/TcpConnection.h"
#include "gamenet/core/net/TcpServer.h"

#include "support/ClientSocket.h"
#include "support/LoopTest.h"
#include "support/TestAssert.h"

#include "../../../src/core/net/detail/EventLoopLifecycleRegistry.h"

#include <atomic>
#include <chrono>
#include <future>
#include <memory>

using namespace std::chrono_literals;

namespace {

using namespace gamenet::net;

void checkForced(const TcpServerStopFuture& future) {
    GAMENET_TEST_ASSERT(future.valid());
    GAMENET_TEST_ASSERT(future.wait_for(0ms) == std::future_status::ready);
    const auto result = future.get();
    GAMENET_TEST_ASSERT(result.outcome == TcpServerStopOutcome::ForcedByImmediateStop);
    GAMENET_TEST_ASSERT(result.initialConnectionCount == 1);
    GAMENET_TEST_ASSERT(result.forcedConnectionCount == 1);
}

void verifyBaseReentry() {
    EventLoop base;
    TcpServer server(&base, InetAddress(0, true), "immediate-first");
    TcpServerStopFuture first;
    TcpServerStopFuture repeated;
    int down = 0;
    server.setConnectionCallback([&](const TcpConnectionPtr& conn) {
        if (conn->connected()) {
            server.stop();
            first = server.stopGracefully({0ms});
            server.stop();
            GAMENET_TEST_ASSERT(server.admissionStats().activeConnections == 1);
            GAMENET_TEST_ASSERT(first.wait_for(0ms) == std::future_status::timeout);
        } else {
            ++down;
            repeated = server.stopGracefully({5s});
            GAMENET_TEST_ASSERT(repeated.wait_for(0ms) == std::future_status::timeout);
        }
    });
    server.start();
    const auto peer = gamenet::test::connectTestClient(server.listenAddress());
    base.runEvery(1ms, [&] {
        if (first.valid() && first.wait_for(0ms) == std::future_status::ready) {
            GAMENET_TEST_ASSERT(down == 1);
            GAMENET_TEST_ASSERT(server.admissionStats().activeConnections == 0);
            checkForced(first);
            checkForced(repeated);
            checkForced(server.stopGracefully());
            base.quit();
        }
    });
    gamenet::test::runLoopWithTimeout(base, 4s, "immediate stop result did not converge");
    gamenet::test::closeTestSocket(peer);
}

void verifyWorkerJoin(bool observeDuringJoin) {
    EventLoop base;
    std::atomic<int> down{0};
    std::atomic<bool> quiescing{false};
    TcpServerStopFuture observation;
    std::weak_ptr<TcpConnection> retired;
    TcpServer server(&base, InetAddress(0, true), "observe-worker-join");
    server.setThreadNum(1);
    server.setThreadInitCallback([&](EventLoop* worker) {
        (void)detail::EventLoopLifecycleRegistry::attachQuiesceParticipant(
            *worker, [&] {
                // The base has released its map and is joining this worker.
                // Observing the result must require neither a base dispatch
                // nor a lock held for the duration of join.
                GAMENET_TEST_ASSERT(!base.isInLoopThread());
                GAMENET_TEST_ASSERT(down == 1);
                GAMENET_TEST_ASSERT(server.admissionStats().activeConnections == 0);
                if (observeDuringJoin) {
                    observation = server.stopGracefully({0ms});
                    GAMENET_TEST_ASSERT(observation.wait_for(0ms) == std::future_status::timeout);
                }
                quiescing = true;
                base.queueInLoop([&] {
                    GAMENET_TEST_ASSERT(retired.expired());
                    if (observeDuringJoin) {
                        checkForced(observation);
                        checkForced(server.stopGracefully());
                    } else {
                        const auto late = server.stopGracefully();
                        GAMENET_TEST_ASSERT(late.wait_for(0ms) == std::future_status::ready);
                        GAMENET_TEST_ASSERT(late.get().outcome == TcpServerStopOutcome::AlreadyStopped);
                        GAMENET_TEST_ASSERT(late.get().initialConnectionCount == 0);
                        GAMENET_TEST_ASSERT(late.get().forcedConnectionCount == 0);
                    }
                    base.quit();
                });
            });
    });
    server.setConnectionCallback([&](const TcpConnectionPtr& conn) {
        if (conn->connected()) {
            retired = conn;
            base.queueInLoop([&] { server.stop(); });
        } else {
            ++down;
        }
    });
    server.start();
    const auto peer = gamenet::test::connectTestClient(server.listenAddress());
    gamenet::test::runLoopWithTimeout(base, 4s, "worker join did not publish stop result");
    gamenet::test::closeTestSocket(peer);
    GAMENET_TEST_ASSERT(quiescing && down == 1);
}

}  // namespace

int main() {
    verifyBaseReentry();
    verifyWorkerJoin(true);
    verifyWorkerJoin(false);
}
