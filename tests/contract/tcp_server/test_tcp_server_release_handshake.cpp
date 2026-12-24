// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "gamenet/core/net/EventLoop.h"
#include "gamenet/core/net/InetAddress.h"
#include "gamenet/core/net/TcpConnection.h"
#include "gamenet/core/net/TcpServer.h"

#include "support/ClientSocket.h"
#include "support/LoopTest.h"
#include "support/TcpServerHarness.h"
#include "support/TestAssert.h"
#include "../../../src/core/net/detail/TcpConnectionConstructionHarness.h"

#include <atomic>
#include <chrono>
#include <future>

using namespace std::chrono_literals;

namespace {

void verifyStopTakesOverQueuedEstablishment(std::chrono::milliseconds timeout) {
    using namespace gamenet::net;
    EventLoop base;
    TcpServer server(&base, InetAddress(0, true), "stop-before-establishment");
    TcpServerStopFuture stop;
    int callbacks = 0;
    server.setConnectionCallback([&](const auto&) { ++callbacks; });
    server.setAdmissionMetricCallback([&](const auto& metric) {
        if (metric.event == TcpServerAdmissionEvent::Accepted) {
            // The establishment task is committed but still on this loop's
            // ordinary queue. Retirement must preserve the stop generation.
            stop = server.stopGracefully({timeout});
        }
    });
    server.start();
    const auto peer = gamenet::test::connectTestClient(server.listenAddress());
    base.runEvery(1ms, [&] {
        if (stop.valid() && stop.wait_for(0ms) == std::future_status::ready) {
            base.quit();
        }
    });
    gamenet::test::runLoopWithTimeout(base, 3s, "stop lost pending establishment");
    gamenet::test::closeTestSocket(peer);
    GAMENET_TEST_ASSERT(callbacks == 0);
    GAMENET_TEST_ASSERT(stop.get().initialConnectionCount == 1);
    GAMENET_TEST_ASSERT(stop.get().outcome == (timeout == 0ms
        ? TcpServerStopOutcome::ForcedAfterTimeout
        : TcpServerStopOutcome::Drained));
    GAMENET_TEST_ASSERT(server.admissionStats().accepted == 1);
    GAMENET_TEST_ASSERT(server.admissionStats().activeConnections == 0);
    GAMENET_TEST_ASSERT(server.connectionCount() == 0);
    GAMENET_TEST_ASSERT(base.attachedLifecycleNodeCount() == 1);
}

void verifyStopDuringRegistration() {
    using namespace gamenet::net;
    EventLoop base;
    TcpServer server(&base, InetAddress(0, true), "stop-before-publication");
    std::promise<void> registered;
    auto armed = registered.get_future();
    std::promise<void> resume;
    auto permission = resume.get_future();
    std::atomic<int> callbacks{0};
    TcpServerStopFuture stopped;
    server.setThreadNum(1);
    server.setThreadInitCallback([&](EventLoop*) {
        detail::TcpConnectionConstructionHarness::beforeNextPublication([&](TcpConnection&) {
            registered.set_value();
            GAMENET_TEST_ASSERT(permission.wait_for(3s) == std::future_status::ready);
        });
    });
    server.setConnectionCallback([&](const auto&) { ++callbacks; });
    server.setAdmissionMetricCallback([&](const auto& metric) {
        if (metric.event == TcpServerAdmissionEvent::Accepted) {
            GAMENET_TEST_ASSERT(armed.wait_for(2s) == std::future_status::ready);
            server.stop();
            stopped = server.stopGracefully();
            resume.set_value();
        }
    });
    server.start();
    const auto peer = gamenet::test::connectTestClient(server.listenAddress());
    base.runEvery(1ms, [&] {
        if (stopped.valid() && stopped.wait_for(0ms) == std::future_status::ready) {
            base.quit();
        }
    });
    gamenet::test::runLoopWithTimeout(base, 5s, "stop during owner registration stalled");
    gamenet::test::closeTestSocket(peer);
    GAMENET_TEST_ASSERT(callbacks == 0);
    GAMENET_TEST_ASSERT(stopped.get().outcome == TcpServerStopOutcome::ForcedByImmediateStop);
    GAMENET_TEST_ASSERT(stopped.get().initialConnectionCount == 1);
    GAMENET_TEST_ASSERT(server.admissionStats().activeConnections == 0);
}

void verifyContextStopReentry() {
    using namespace gamenet::net;
    EventLoop base;
    TcpServer server(&base, InetAddress(0, true), "context-stop-reentry");
    TcpServerStopFuture stop;
    bool released = false;
    struct Context {
        TcpServer& server;
        bool& released;
        ~Context() {
            server.stop();
            released = true;
        }
    };
    server.setConnectionCallback([&](const TcpConnectionPtr& conn) {
        if (conn->connected()) {
            conn->setContext(std::make_shared<Context>(server, released));
            server.stop();
            stop = server.stopGracefully();
        }
    });
    server.start();
    const auto peer = gamenet::test::connectTestClient(server.listenAddress());
    base.runEvery(1ms, [&] {
        if (stop.valid() && stop.wait_for(0ms) == std::future_status::ready) {
            GAMENET_TEST_ASSERT(released);
            base.quit();
        }
    });
    gamenet::test::runLoopWithTimeout(base, 4s, "context re-entry stalled stop");
    gamenet::test::closeTestSocket(peer);
    GAMENET_TEST_ASSERT(stop.get().outcome == TcpServerStopOutcome::ForcedByImmediateStop);
}

}  // namespace

int main() {
    verifyStopDuringRegistration();
    verifyContextStopReentry();
    verifyStopTakesOverQueuedEstablishment(0ms);
    verifyStopTakesOverQueuedEstablishment(2s);
    constexpr int clientCount = 6;

    gamenet::net::EventLoop baseLoop;
    gamenet::net::TcpServer server(
        &baseLoop,
        gamenet::net::InetAddress(0, true),
        "server-release-handshake-contract");
    server.setThreadNum(2);

    std::atomic<int> connected{0};
    std::atomic<int> disconnected{0};
    std::atomic<bool> reenteredStop{false};
    std::promise<gamenet::net::TcpServerStopFuture> publishedPromise;
    auto publishedFuture = publishedPromise.get_future();
    gamenet::test::WorkerLoopTracker workerLoops;

    server.setConnectionCallback(
        [&](const gamenet::net::TcpConnectionPtr& connection) {
            GAMENET_TEST_ASSERT(
                connection->getLoop()->isInLoopThread());
            workerLoops.recordCurrentThread();
            if (connection->connected()) {
                if (connected.fetch_add(1) + 1 == clientCount) {
                    publishedPromise.set_value(
                        server.stopGracefully(
                            gamenet::net::TcpServerStopOptions{
                                .drainTimeout = 0ms,
                            }));
                }
                return;
            }

            GAMENET_TEST_ASSERT(connection->socketClosed());
            GAMENET_TEST_ASSERT(
                connection->closePhase() ==
                gamenet::net::TcpConnectionClosePhase::Closed);
            disconnected.fetch_add(1);
            if (!reenteredStop.exchange(true)) {
                // Re-entry while worker cleanup is active must coalesce with
                // the current generation rather than starting an early join.
                server.stop();
            }
        });

    server.start();
    auto clients =
        gamenet::test::connectTestClients(server.listenAddress(), clientCount);
    gamenet::net::TcpServerStopFuture stopFuture;
    gamenet::net::TcpServerStopResult result;

    const auto completionTimer = baseLoop.runEvery(1ms, [&] {
        if (!stopFuture.valid() &&
            publishedFuture.wait_for(0ms) == std::future_status::ready) {
            stopFuture = publishedFuture.get();
        }
        if (!stopFuture.valid()) {
            return;
        }
        if (stopFuture.wait_for(0ms) != std::future_status::ready) {
            return;
        }
        result = stopFuture.get();
        GAMENET_TEST_ASSERT(server.connectionCount() == 0);
        baseLoop.quit();
    });

    gamenet::test::runLoopWithTimeout(
        baseLoop,
        4s,
        "TcpServer BaseReleased/worker-ack handshake did not converge");
    baseLoop.cancel(completionTimer);
    gamenet::test::closeTestSockets(clients);

    workerLoops.requireAtLeast(2);
    GAMENET_TEST_ASSERT(connected.load() == clientCount);
    GAMENET_TEST_ASSERT(disconnected.load() == clientCount);
    GAMENET_TEST_ASSERT(reenteredStop.load());
    GAMENET_TEST_ASSERT(
        result.outcome ==
        gamenet::net::TcpServerStopOutcome::ForcedByImmediateStop);
    GAMENET_TEST_ASSERT(
        result.initialConnectionCount ==
        static_cast<std::size_t>(clientCount));
    GAMENET_TEST_ASSERT(
        result.forcedConnectionCount ==
        static_cast<std::size_t>(clientCount));
    return 0;
}
