// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "gamenet/core/net/EventLoop.h"
#include "gamenet/core/net/SocketsOps.h"
#include "gamenet/core/net/TcpConnection.h"
#include "gamenet/core/net/TcpServer.h"

#include "support/ClientSocket.h"
#include "support/LoopTest.h"
#include "support/TestAssert.h"

#include "../../../src/core/net/detail/TcpConnectionConstructionHarness.h"

#include <atomic>
#include <chrono>
#include <future>
#include <memory>

using namespace std::chrono_literals;

namespace {

bool peerClosed(gamenet::net::SocketFd fd) {
    using namespace gamenet::net;
    char byte{};
    const auto n = sockets::read(fd, &byte, 1);
    if (n >= 0) {
        GAMENET_TEST_ASSERT(n == 0);
        return true;
    }
    const auto error = sockets::lastError();
    return !sockets::isWouldBlock(error) && !sockets::isInterrupted(error);
}

struct OwnerReleaseCheck {
    gamenet::net::EventLoop* owner;
    std::promise<void>& released;

    ~OwnerReleaseCheck() {
        GAMENET_TEST_ASSERT(owner->isInLoopThread());
        released.set_value();
    }
};

enum class ExpiryPoint { Queued, BeforePublication, ReentrantStop, StopAfterRollback };

void verifyExpiry(ExpiryPoint point) {
    using namespace gamenet::net;
    const bool stopOnTimeout = point == ExpiryPoint::ReentrantStop;
    const bool stopAfterRollback = point == ExpiryPoint::StopAfterRollback;
    const bool pauseAtPublication = point == ExpiryPoint::BeforePublication || stopAfterRollback;
    EventLoop base;
    EventLoop* worker = nullptr;
    std::promise<void> registered;
    auto registration = registered.get_future();
    std::promise<void> released;
    auto finalRelease = released.get_future();
    std::promise<void> release;
    auto permission = release.get_future();
    std::promise<void> processed;
    auto barrier = processed.get_future();
    std::atomic<int> up{0};
    std::atomic<int> down{0};
    int expired = 0;
    int accepted = 0;
    int authenticated = 0;
    SocketFd replacement = kInvalidSocket;
    TcpServerStopFuture stop;
    TcpServer server(&base, InetAddress(0, true), "deadline-before-establishment");
    server.setThreadNum(1);
    server.setAdmissionOptions(TcpServerAdmissionOptions{
        .maxConnections = 1,
        .maxConnectionsPerPeer = 1,
        .unauthenticatedTimeout = 100ms,
        .authenticationDeadlineResolution = 5ms,
    });
    server.setThreadInitCallback([&](EventLoop* owner) {
        worker = owner;
        if (pauseAtPublication) {
            detail::TcpConnectionConstructionHarness::beforeNextPublication([&](TcpConnection& conn) {
                GAMENET_TEST_ASSERT(worker->attachedLifecycleNodeCount() == 2);
                conn.setContext(std::make_shared<OwnerReleaseCheck>(worker, released));
                registered.set_value();
                GAMENET_TEST_ASSERT(permission.wait_for(3s) == std::future_status::ready);
            });
            return;
        }
        owner->queueInLoop([&] {
            GAMENET_TEST_ASSERT(permission.wait_for(3s) == std::future_status::ready);
        });
    });
    server.setConnectionCallback([&](const TcpConnectionPtr& conn) {
        GAMENET_TEST_ASSERT(worker->isInLoopThread());
        if (conn->connected()) {
            ++up;
            GAMENET_TEST_ASSERT(server.tryMarkConnectionAuthenticated(conn) == PostResult::Accepted);
        } else {
            ++down;
        }
    });
    server.setAdmissionMetricCallback([&](const TcpServerAdmissionMetric& metric) {
        GAMENET_TEST_ASSERT(base.isInLoopThread());
        if (metric.event == TcpServerAdmissionEvent::Accepted) {
            ++accepted;
            if (pauseAtPublication && accepted == 1) {
                GAMENET_TEST_ASSERT(registration.wait_for(2s) == std::future_status::ready);
            }
        } else if (metric.event == TcpServerAdmissionEvent::AuthenticationTimedOut) {
            ++expired;
            GAMENET_TEST_ASSERT(expired == 1 && accepted == 1);
            if (stopOnTimeout) {
                stop = server.stopGracefully({1s});
            }
            // Queue a marker behind establishment. Let the owner finish
            // inside this callback to detect cancellation published too late.
            worker->queueInLoop([&] {
                GAMENET_TEST_ASSERT(worker->attachedLifecycleNodeCount() == 1);
                processed.set_value();
            });
            release.set_value();
            GAMENET_TEST_ASSERT(barrier.wait_for(2s) == std::future_status::ready);
            GAMENET_TEST_ASSERT(up == 0 && down == 0);
            if (stopAfterRollback) {
                // This call consumes the pending rollback on the base. The
                // outer deadline frame cannot keep the final owner alive.
                stop = server.stopGracefully({1s});
                GAMENET_TEST_ASSERT(finalRelease.wait_for(2s) == std::future_status::ready);
            }
        } else if (metric.event == TcpServerAdmissionEvent::Authenticated) {
            ++authenticated;
            GAMENET_TEST_ASSERT(authenticated == 1 && accepted == 2);
            gamenet::test::closeTestSocket(replacement);
            replacement = kInvalidSocket;
        }
    });
    server.start();
    const auto first = gamenet::test::connectTestClient(server.listenAddress());
    bool observedClose = false;
    base.runEvery(1ms, [&] {
        if (!observedClose) {
            observedClose = peerClosed(first);
        }
        if (!observedClose || server.admissionStats().activeConnections != 0) {
            return;
        }
        GAMENET_TEST_ASSERT(server.connectionCount() == 0);
        GAMENET_TEST_ASSERT(expired == 1);
        if (stop.valid()) {
            if (stop.wait_for(0ms) == std::future_status::ready) {
                base.quit();
            }
        } else if (accepted == 1 && replacement == kInvalidSocket) {
            GAMENET_TEST_ASSERT(up == 0 && down == 0);
            replacement = gamenet::test::connectTestClient(server.listenAddress());
        } else if (authenticated == 1 && down == 1) {
            stop = server.stopGracefully({1s});
        }
    });
    gamenet::test::runLoopWithTimeout(base, 5s, "deadline did not retire pending admission");
    gamenet::test::closeTestSocket(first);
    GAMENET_TEST_ASSERT(stop.get().outcome == TcpServerStopOutcome::Drained);
    GAMENET_TEST_ASSERT(stop.get().initialConnectionCount == (stopOnTimeout ? 1U : 0U));
    GAMENET_TEST_ASSERT(stop.get().forcedConnectionCount == 0);
    const auto stats = server.admissionStats();
    const bool replaced = !stopOnTimeout && !stopAfterRollback;
    GAMENET_TEST_ASSERT(stats.accepted == (replaced ? 2U : 1U));
    GAMENET_TEST_ASSERT(stats.authenticationTimedOut == 1);
    GAMENET_TEST_ASSERT(stats.authenticated == (replaced ? 1U : 0U));
    GAMENET_TEST_ASSERT(stats.rejectedConnectionLimit == 0 && stats.rejectedPerPeerLimit == 0);
    GAMENET_TEST_ASSERT(up == (replaced ? 1 : 0) && down == up);
    if (pauseAtPublication) {
        GAMENET_TEST_ASSERT(finalRelease.wait_for(0ms) == std::future_status::ready);
    }
    GAMENET_TEST_ASSERT(base.attachedLifecycleNodeCount() == 1);
}

}  // namespace

int main() {
    verifyExpiry(ExpiryPoint::Queued);
    verifyExpiry(ExpiryPoint::BeforePublication);
    verifyExpiry(ExpiryPoint::ReentrantStop);
    verifyExpiry(ExpiryPoint::StopAfterRollback);
}
