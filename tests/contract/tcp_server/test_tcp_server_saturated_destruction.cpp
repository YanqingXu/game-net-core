// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "gamenet/core/net/EventLoop.h"
#include "gamenet/core/net/TcpConnection.h"
#include "gamenet/core/net/TcpServer.h"

#include "support/ClientSocket.h"
#include "support/LoopTest.h"
#include "support/TestAssert.h"

#include "../../../src/core/net/detail/EventLoopActiveBatchHarness.h"

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <thread>

using namespace std::chrono_literals;

namespace {

void verifyFullWorkerQueues() {
    using namespace gamenet::net;
    EventLoop base;
    std::atomic<int> up{0};
    std::atomic<int> down{0};
    std::atomic<int> drained{0};
    std::atomic<int> closed{0};
    std::weak_ptr<TcpConnection> retired;
    auto server = std::make_unique<TcpServer>(
        &base, InetAddress(0, true), "saturated-destruction");
    server->setThreadNum(1);
    server->setThreadInitCallback([](EventLoop* owner) {
        detail::EventLoopActiveBatchHarness::configurePendingFunctorCapacity(
            *owner, 2, 1, 1);
    });
    server->setCloseInfoCallback([&](const auto& conn, const auto&) {
        GAMENET_TEST_ASSERT(conn->getLoop()->isInLoopThread());
        GAMENET_TEST_ASSERT(conn->socketClosed());
        GAMENET_TEST_ASSERT(conn->closePhase() == TcpConnectionClosePhase::Closed);
        ++closed;
    });
    server->setConnectionCallback([&](const TcpConnectionPtr& conn) {
        auto* owner = conn->getLoop();
        GAMENET_TEST_ASSERT(owner != &base && owner->isInLoopThread());
        if (conn->disconnected()) {
            ++down;
            return;
        }
        ++up;
        retired = conn;
        for (int i = 0; i < 3; ++i) {
            owner->queueInLoop([&] { ++drained; });
        }
        GAMENET_TEST_ASSERT(owner->pendingFunctorCount() == 3);
        const auto before = owner->lifecycleSignalCount();
        base.queueInLoop([&] {
            GAMENET_TEST_ASSERT(server->connectionCount() == 1);
            server.reset();
            GAMENET_TEST_ASSERT(down == 1 && closed == 1);
            GAMENET_TEST_ASSERT(drained == 3);
            GAMENET_TEST_ASSERT(retired.expired());
            GAMENET_TEST_ASSERT(base.attachedLifecycleNodeCount() == 0);
            base.quit();
        });
        // Keep both queues full until the destructor commits its signal.
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (owner->lifecycleSignalCount() == before) {
            GAMENET_TEST_ASSERT(std::chrono::steady_clock::now() < deadline);
            std::this_thread::yield();
        }
        GAMENET_TEST_ASSERT(owner->pendingFunctorCount() == 3);
        GAMENET_TEST_ASSERT(owner->rejectedFunctorCount() == 0);
    });
    server->start();
    const auto peer = gamenet::test::connectTestClient(server->listenAddress());
    gamenet::test::runLoopWithTimeout(base, 5s, "saturated server destruction stalled");
    gamenet::test::closeTestSocket(peer);
    GAMENET_TEST_ASSERT(up == 1 && down == 1 && closed == 1);
}

void verifyQueuedAuthentication() {
    using namespace gamenet::net;
    EventLoop base;
    std::promise<void> submitted;
    auto ready = submitted.get_future();
    std::weak_ptr<TcpConnection> retired;
    auto server = std::make_unique<TcpServer>(
        &base, InetAddress(0, true), "destroy-before-mark");
    server->setThreadNum(1);
    server->setAdmissionOptions({.unauthenticatedTimeout = 5s});
    server->setConnectionCallback([&](const TcpConnectionPtr& conn) {
        if (!conn->connected()) {
            return;
        }
        retired = conn;
        base.queueInLoop([&] {
            GAMENET_TEST_ASSERT(ready.wait_for(2s) == std::future_status::ready);
            server.reset();
            // The mark still awaits dispatch, but the worker has joined.
            GAMENET_TEST_ASSERT(retired.expired());
            base.quit();
        });
        GAMENET_TEST_ASSERT(server->tryMarkConnectionAuthenticated(conn) == PostResult::Accepted);
        submitted.set_value();
    });
    server->start();
    const auto peer = gamenet::test::connectTestClient(server->listenAddress());
    gamenet::test::runLoopWithTimeout(base, 5s, "queued authentication survived its server");
    gamenet::test::closeTestSocket(peer);
    GAMENET_TEST_ASSERT(!server && base.attachedLifecycleNodeCount() == 0);
}

void verifyQueuedEstablishment() {
    using namespace gamenet::net;
    EventLoop base;
    std::atomic<int> callbacks{0};
    auto server = std::make_unique<TcpServer>(
        &base, InetAddress(0, true), "destruction-before-establishment");
    server->setThreadNum(1);
    server->setThreadInitCallback([](EventLoop* owner) {
        owner->queueInLoop([owner] {
            // Keep the admitted establishment behind this task until the
            // destructor has revoked server access and requested worker quit.
            const auto deadline = std::chrono::steady_clock::now() + 3s;
            while (owner->phase() == EventLoopPhase::Running) {
                GAMENET_TEST_ASSERT(std::chrono::steady_clock::now() < deadline);
                std::this_thread::yield();
            }
        });
    });
    server->setConnectionCallback([&](const auto&) { ++callbacks; });
    server->setAdmissionMetricCallback([&](const auto& metric) {
        if (metric.event == TcpServerAdmissionEvent::Accepted) {
            base.queueInLoop([&] {
                GAMENET_TEST_ASSERT(server->connectionCount() == 1);
                server.reset();
                base.quit();
            });
        }
    });
    server->start();
    const auto peer = gamenet::test::connectTestClient(server->listenAddress());
    gamenet::test::runLoopWithTimeout(base, 5s, "pending establishment survived destruction");
    gamenet::test::closeTestSocket(peer);
    GAMENET_TEST_ASSERT(!server && callbacks == 0);
    GAMENET_TEST_ASSERT(base.attachedLifecycleNodeCount() == 0);
}

void verifyBaseLoopDrain() {
    using namespace gamenet::net;
    EventLoop base;
    int up = 0;
    int down = 0;
    std::weak_ptr<TcpConnection> retired;
    auto server = std::make_unique<TcpServer>(
        &base, InetAddress(0, true), "base-owner-destruction");
    TcpServer* retiring = nullptr;
    TcpServerStopFuture observed;
    server->setConnectionCallback([&](const TcpConnectionPtr& conn) {
        GAMENET_TEST_ASSERT(base.isInLoopThread());
        if (conn->connected()) {
            ++up;
            retired = conn;
            base.queueInLoop([&] {
                retiring = server.get();
                server.reset();
                retiring = nullptr;
                // An outstanding IOCP cancellation must finish during quit.
                base.quit();
            });
        } else {
            ++down;
            // IOCP may deliver this callback after the destructor returns.
            if (retiring) {
                GAMENET_TEST_ASSERT(
                    retiring->tryMarkConnectionAuthenticated(conn) ==
                    PostResult::OwnerUnavailable);
                retiring->stop();
                observed = retiring->stopGracefully();
                GAMENET_TEST_ASSERT(observed.wait_for(0ms) == std::future_status::ready);
                GAMENET_TEST_ASSERT(observed.get().outcome == TcpServerStopOutcome::ServerDestroyed);
            }
            GAMENET_TEST_ASSERT(conn->socketClosed());
            GAMENET_TEST_ASSERT(conn->closePhase() == TcpConnectionClosePhase::Closed);
        }
    });
    server->start();
    const auto peer = gamenet::test::connectTestClient(server->listenAddress());
    gamenet::test::runLoopWithTimeout(base, 5s, "base owner did not drain cancellation");
    gamenet::test::closeTestSocket(peer);
    GAMENET_TEST_ASSERT(!server && up == 1 && down == 1);
#ifndef _WIN32
    GAMENET_TEST_ASSERT(observed.valid());
#endif
    GAMENET_TEST_ASSERT(retired.expired());
    GAMENET_TEST_ASSERT(base.attachedLifecycleNodeCount() == 0);
}

}  // namespace

int main() {
    verifyFullWorkerQueues();
    verifyQueuedEstablishment();
    verifyQueuedAuthentication();
    verifyBaseLoopDrain();
}
