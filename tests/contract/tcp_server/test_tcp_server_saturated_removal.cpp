// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "gamenet/core/net/EventLoop.h"
#include "gamenet/core/net/TcpConnection.h"
#include "gamenet/core/net/TcpServer.h"

#include "support/ClientSocket.h"
#include "support/LoopTest.h"
#include "support/TestAssert.h"

#include <atomic>
#include <chrono>
#include <future>
#include <memory>

using namespace std::chrono_literals;

namespace {

struct ReleaseCheck {
    gamenet::net::EventLoop* owner;
    std::atomic<int>& releases;
    std::promise<void>* released{nullptr};

    ~ReleaseCheck() {
        GAMENET_TEST_ASSERT(owner->isInLoopThread());
        ++releases;
        if (released) {
            released->set_value();
        }
    }
};

void verifyRemoval(int workers) {
    using namespace gamenet::net;
    EventLoop base(EventLoopOptions{
        .maxPendingFunctors = 1,
        .reservedPendingFunctors = 1,
        .maxFunctorsPerIteration = 1,
    });
    std::atomic<int> up{0};
    std::atomic<int> down{0};
    std::atomic<int> errors{0};
    std::atomic<int> releases{0};
    std::promise<void> saturated;
    std::promise<void> ownerFinished;
    auto full = saturated.get_future();
    auto finished = ownerFinished.get_future();
    int drained = 0;
    TcpServer server(&base, InetAddress(0, true), "saturated-removal");
    server.setThreadNum(workers);
    server.setAdmissionOptions(TcpServerAdmissionOptions{
        .maxConnections = 1,
        .maxConnectionsPerPeer = 1,
        .unauthenticatedTimeout = 10s,
    });
    server.setCallbackExceptionHandler([&](const auto&, const auto&) { ++errors; });
    const auto fill = [&] {
        base.queueInLoop([&] { ++drained; });
        base.queueInLoop([&] { ++drained; });
        GAMENET_TEST_ASSERT(base.pendingFunctorCount() == 2);
    };
    server.setConnectionCallback([&](const TcpConnectionPtr& conn) {
        auto* owner = conn->getLoop();
        GAMENET_TEST_ASSERT(owner->isInLoopThread());
        if (conn->connected()) {
            ++up;
            conn->setContext(std::make_shared<ReleaseCheck>(owner, releases));
            conn->forceClose();
            return;
        }
        GAMENET_TEST_ASSERT(conn->socketClosed());
        if (++down != 1) {
            return;
        }
        if (owner == &base) {
            fill();
            return;
        }
        base.queueInLoop([&] {
            fill();
            saturated.set_value();
            GAMENET_TEST_ASSERT(finished.wait_for(3s) == std::future_status::ready);
        });
        GAMENET_TEST_ASSERT(full.wait_for(3s) == std::future_status::ready);
        // The base cannot drain a single functor until close has returned.
        owner->queueInLoop([&, owner] {
            GAMENET_TEST_ASSERT(owner->attachedLifecycleNodeCount() == 1);
            ownerFinished.set_value();
        });
    });
    server.start();
    const auto initialNodes = base.attachedLifecycleNodeCount();
    const auto first = gamenet::test::connectTestClient(server.listenAddress());
    SocketFd second = kInvalidSocket;
    TcpServerStopFuture stop;
    base.runEvery(1ms, [&] {
        if (stop.valid()) {
            if (stop.wait_for(0ms) == std::future_status::ready) {
                GAMENET_TEST_ASSERT(stop.get().outcome == TcpServerStopOutcome::Drained);
                base.quit();
            }
            return;
        }
        if (drained != 2 || server.connectionCount() != 0) {
            return;
        }
        GAMENET_TEST_ASSERT(errors == 0);
        GAMENET_TEST_ASSERT(base.rejectedFunctorCount() == 0);
        GAMENET_TEST_ASSERT(base.attachedLifecycleNodeCount() == initialNodes);
        GAMENET_TEST_ASSERT(server.admissionStats().activeConnections == 0);
        if (second == kInvalidSocket) {
            second = gamenet::test::connectTestClient(server.listenAddress());
        } else if (down == 2) {
            stop = server.stopGracefully({1s});
        }
    });
    gamenet::test::runLoopWithTimeout(base, 5s, "normal removal did not release admission");
    gamenet::test::closeTestSocket(first);
    gamenet::test::closeTestSocket(second);
    GAMENET_TEST_ASSERT(up == 2 && down == 2 && errors == 0);
    GAMENET_TEST_ASSERT(releases == 2);
    GAMENET_TEST_ASSERT(server.admissionStats().accepted == 2);
    GAMENET_TEST_ASSERT(server.admissionStats().authenticationTimedOut == 0);
    GAMENET_TEST_ASSERT(base.attachedLifecycleNodeCount() == 1);
}

void verifyObserverRelease(gamenet::net::TcpServerAdmissionEvent event) {
    using namespace gamenet::net;
    EventLoop base;
    std::atomic<int> releases{0};
    std::promise<void> closed;
    auto afterClose = closed.get_future();
    std::promise<void> released;
    auto finalRelease = released.get_future();
    TcpServerStopFuture stop;
    TcpServer server(&base, InetAddress(0, true), "reentrant-admission-removal");
    server.setThreadNum(1);
    server.setAdmissionOptions({.unauthenticatedTimeout = 250ms,
                                .authenticationDeadlineResolution = 5ms});
    std::promise<std::weak_ptr<TcpConnection>> published;
    auto connection = published.get_future();
    server.setConnectionCallback([&](const TcpConnectionPtr& conn) {
        auto* owner = conn->getLoop();
        if (conn->connected()) {
            conn->setContext(std::make_shared<ReleaseCheck>(owner, releases, &released));
            published.set_value(conn);
            if (event == TcpServerAdmissionEvent::Authenticated) {
                GAMENET_TEST_ASSERT(server.tryMarkConnectionAuthenticated(conn) == PostResult::Accepted);
            }
        } else {
            owner->queueInLoop([&] { closed.set_value(); });
        }
    });
    server.setAdmissionMetricCallback([&](const auto& metric) {
        if (metric.event != event) {
            return;
        }
        GAMENET_TEST_ASSERT(connection.wait_for(2s) == std::future_status::ready);
        {
            const auto target = connection.get().lock();
            GAMENET_TEST_ASSERT(target);
            target->forceClose();
        }
        GAMENET_TEST_ASSERT(afterClose.wait_for(2s) == std::future_status::ready);
        // Stop consumes the closed entry before this metric returns.
        stop = server.stopGracefully({2s});
        GAMENET_TEST_ASSERT(finalRelease.wait_for(2s) == std::future_status::ready);
    });
    server.start();
    const auto peer = gamenet::test::connectTestClient(server.listenAddress());
    base.runEvery(1ms, [&] {
        if (stop.valid() && stop.wait_for(0ms) == std::future_status::ready) {
            base.quit();
        }
    });
    gamenet::test::runLoopWithTimeout(base, 6s, "admission observer retained a worker connection");
    gamenet::test::closeTestSocket(peer);
    GAMENET_TEST_ASSERT(releases == 1);
    GAMENET_TEST_ASSERT(stop.get().initialConnectionCount == 0);
    GAMENET_TEST_ASSERT(server.admissionStats().activeConnections == 0);
}

}  // namespace

int main() {
    verifyRemoval(0);
    verifyRemoval(1);
    using gamenet::net::TcpServerAdmissionEvent;
    verifyObserverRelease(TcpServerAdmissionEvent::Accepted);
    verifyObserverRelease(TcpServerAdmissionEvent::Authenticated);
    verifyObserverRelease(TcpServerAdmissionEvent::AuthenticationTimedOut);
}
