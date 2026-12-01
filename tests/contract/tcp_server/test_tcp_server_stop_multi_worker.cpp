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
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

namespace {

void testDestroyedServerRetiresDisconnectedWorker() {
    using namespace gamenet::net;
    using namespace std::chrono_literals;
    EventLoop baseLoop;
    std::atomic<unsigned> workerExceptions{0};
    std::weak_ptr<TcpConnection> observation;
    auto server = std::make_unique<TcpServer>(
        &baseLoop, InetAddress(0, true), "server-destroy-worker-contract");
    server->setThreadNum(1);
    server->setThreadInitCallback([&](EventLoop* worker) {
        worker->setCallbackExceptionHandler([&](const EventLoopCallbackException&) {
            ++workerExceptions;
            return EventLoopCallbackExceptionAction::Continue;
        });
    });
    SocketFd peer = kInvalidSocket;
    server->setConnectionCallback([&](const TcpConnectionPtr& connection) {
        auto* worker = connection->getLoop();
        worker->assertInLoopThread();
        if (connection->connected()) {
            observation = connection;
            baseLoop.queueInLoop([&] { gamenet::test::closeTestSocket(peer); });
            return;
        }

        baseLoop.queueInLoop([&] {
            GAMENET_TEST_ASSERT(server->connectionCount() == 1);
            baseLoop.quit();
            server.reset();
        });
        // Hold this last disconnect callback until destruction has sealed the
        // server lifetime and the pool requests worker quit. Its already queued
        // owner cleanup must then retire the connection without calling base.
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (worker->phase() == EventLoopPhase::Running) {
            GAMENET_TEST_ASSERT(std::chrono::steady_clock::now() < deadline);
            std::this_thread::yield();
        }
    });
    server->start();
    peer = gamenet::test::connectTestClient(server->listenAddress());
    gamenet::test::runLoopWithTimeout(baseLoop, 3s, "server destruction failed to drain");
    GAMENET_TEST_ASSERT(!server && observation.expired());
    GAMENET_TEST_ASSERT(workerExceptions.load() == 0);
}

}  // namespace

int main() {
    testDestroyedServerRetiresDisconnectedWorker();
    constexpr int clientCount = 4;

    gamenet::net::EventLoop baseLoop;
    gamenet::net::TcpServer server(
        &baseLoop,
        gamenet::net::InetAddress(0, true),
        "server-stop-multi-worker-contract");
    server.setThreadNum(2);

    std::atomic<int> connectedCallbackCount{0};
    std::atomic<int> disconnectedCallbackCount{0};
    std::atomic<bool> stopQueued{false};
    gamenet::test::WorkerLoopTracker workerLoopTracker;

    server.setConnectionCallback([&](const gamenet::net::TcpConnectionPtr& conn) {
        GAMENET_TEST_ASSERT(conn->getLoop()->isInLoopThread());

        if (conn->connected()) {
            workerLoopTracker.recordCurrentThread();

            const int connected = connectedCallbackCount.fetch_add(1) + 1;
            if (connected == clientCount && !stopQueued.exchange(true)) {
                baseLoop.runInLoop([&] {
                    GAMENET_TEST_ASSERT(baseLoop.isInLoopThread());
                    GAMENET_TEST_ASSERT(server.connectionCount() == clientCount);

                    // server-stop-multi-worker-contract: base-loop stop()
                    // must force-close worker-owned connections and leave
                    // base-loop bookkeeping empty after teardown converges.
                    server.stop();
                });
            }
            return;
        }

        const int disconnected = disconnectedCallbackCount.fetch_add(1) + 1;
        if (disconnected == clientCount) {
            baseLoop.runInLoop([&] {
                GAMENET_TEST_ASSERT(baseLoop.isInLoopThread());
                GAMENET_TEST_ASSERT(server.connectionCount() == 0);
                baseLoop.runAfter(std::chrono::milliseconds(50), [&] { baseLoop.quit(); });
            });
        }
    });

    server.start();
    auto clientFds = gamenet::test::connectTestClients(server.listenAddress(), clientCount);

    gamenet::test::runLoopWithTimeout(
        baseLoop,
        std::chrono::seconds(3),
        "timed out waiting for multi-worker server.stop() teardown");

    gamenet::test::closeTestSockets(clientFds);

    workerLoopTracker.requireAtLeast(2);
    GAMENET_TEST_ASSERT(stopQueued.load());
    GAMENET_TEST_ASSERT(connectedCallbackCount.load() == clientCount);
    GAMENET_TEST_ASSERT(disconnectedCallbackCount.load() == clientCount);
    GAMENET_TEST_ASSERT(server.connectionCount() == 0);

    return 0;
}
