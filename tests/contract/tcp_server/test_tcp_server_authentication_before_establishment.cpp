// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "gamenet/core/net/EventLoop.h"
#include "gamenet/core/net/EventLoopMetrics.h"
#include "gamenet/core/net/SocketsOps.h"
#include "gamenet/core/net/TcpConnection.h"
#include "gamenet/core/net/TcpServer.h"

#include "support/ClientSocket.h"
#include "support/LoopTest.h"
#include "support/TestAssert.h"

#include "../../../src/core/net/detail/EventLoopActiveBatchHarness.h"
#include "../../../src/core/net/detail/TcpConnectionConstructionHarness.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <future>
#include <memory>
#include <thread>

using namespace std::chrono_literals;

namespace {

#ifdef _WIN32
constexpr int peerReset = WSAECONNRESET;
constexpr int notConnected = WSAENOTCONN;
constexpr int wouldBlock = WSAEWOULDBLOCK;
constexpr int interrupted = WSAEINTR;
#else
constexpr int peerReset = ECONNRESET;
constexpr int notConnected = ENOTCONN;
constexpr int wouldBlock = EWOULDBLOCK;
constexpr int interrupted = EINTR;
#endif

enum class PeerRead { Pending, Closed, Unexpected };

PeerRead classifyRead(int count, int error) {
    using namespace gamenet::net;
    if (count >= 0) {
        return count == 0 ? PeerRead::Closed : PeerRead::Unexpected;
    }
    if (sockets::isWouldBlock(error) || sockets::isInterrupted(error)) {
        return PeerRead::Pending;
    }
    return error == peerReset ? PeerRead::Closed : PeerRead::Unexpected;
}

void verifyPeerReadContract() {
    GAMENET_TEST_ASSERT(classifyRead(0, 0) == PeerRead::Closed);
    GAMENET_TEST_ASSERT(classifyRead(-1, peerReset) == PeerRead::Closed);
    GAMENET_TEST_ASSERT(classifyRead(-1, wouldBlock) == PeerRead::Pending);
    GAMENET_TEST_ASSERT(classifyRead(-1, interrupted) == PeerRead::Pending);
    GAMENET_TEST_ASSERT(classifyRead(-1, notConnected) == PeerRead::Unexpected);
    GAMENET_TEST_ASSERT(classifyRead(-1, EINVAL) == PeerRead::Unexpected);
    GAMENET_TEST_ASSERT(classifyRead(1, 0) == PeerRead::Unexpected);
}

bool peerClosed(gamenet::net::SocketFd fd) {
    using namespace gamenet::net;
    char byte{};
    const auto n = sockets::read(fd, &byte, 1);
    const auto result = classifyRead(static_cast<int>(n), n < 0 ? sockets::lastError() : 0);
    GAMENET_TEST_ASSERT(result != PeerRead::Unexpected);
    return result == PeerRead::Closed;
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
        if (accepted == 0) {
            return;  // connectTestClient may still be completing its handshake.
        }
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

void verifyDeferredTimeoutDestruction() {
    using namespace gamenet::net;
    EventLoop base;
    int up = 0;
    int down = 0;
    int expired = 0;
    std::weak_ptr<TcpConnection> retired;
    auto server = std::make_unique<TcpServer>(
        &base, InetAddress(0, true), "deferred-timeout-destruction");
    server->setAdmissionOptions({.unauthenticatedTimeout = 100ms,
                                 .authenticationDeadlineResolution = 5ms});
    server->setConnectionCallback([&](const TcpConnectionPtr& conn) {
        if (conn->connected()) {
            ++up;
            retired = conn;
        } else {
            ++down;
        }
    });
    server->setAdmissionMetricCallback([&](const auto& metric) {
        if (metric.event == TcpServerAdmissionEvent::AuthenticationTimedOut) {
            ++expired;
            GAMENET_TEST_ASSERT(up == 1 && down == 0);
            server->stop();
            // The deadline driver still needs its server after this callback.
            base.queueInLoop([&] { server.reset(); });
        }
    });
    server->start();
    const auto peer = gamenet::test::connectTestClient(server->listenAddress());
    base.runEvery(1ms, [&] {
        if (!server && down == 1 && retired.expired()) {
            base.quit();
        }
    });
    gamenet::test::runLoopWithTimeout(base, 5s, "deferred timeout teardown stalled");
    gamenet::test::closeTestSocket(peer);
    GAMENET_TEST_ASSERT(!server && expired == 1 && up == 1 && down == 1);
    GAMENET_TEST_ASSERT(base.attachedLifecycleNodeCount() == 0);
}

void verifyDeadlineBatchAtQuit() {
    using namespace gamenet::net;
    constexpr auto timeout = 100ms;
    constexpr auto resolution = 10ms;
    EventLoop base;
    int accepted = 0;
    int expired = 0;
    std::size_t extracted = 0;
    int controls = 0;
    base.runAfter(1h, [&] { ++controls; });
    const auto watchdog = base.runAfter(5s, [] {
        GAMENET_TEST_FAIL("pending deadline survived loop quit");
    });
    auto server = std::make_unique<TcpServer>(
        &base, InetAddress(0, true), "deadline-batch-at-quit");
    server->setThreadNum(1);
    server->setAdmissionOptions({.unauthenticatedTimeout = timeout,
                                 .authenticationDeadlineResolution = resolution,
                                 .maxAuthenticationTimeoutsPerAdvance = 1});
    base.setEventLoopMetricCallback([&](const EventLoopMetricSample& sample) {
        if (!server && sample.event == EventLoopMetricEvent::TimersDrained) {
            extracted = sample.drainedWork;
        }
    });
    server->setAdmissionMetricCallback([&](const auto& metric) {
        if (metric.event == TcpServerAdmissionEvent::Accepted) {
            if (++accepted == 2) {
                // Both deadlines are registered. Hold the base through the
                // latest possible bucket boundary so one advance leaves work.
                std::this_thread::sleep_for(timeout + resolution);
            }
        } else if (metric.event == TcpServerAdmissionEvent::AuthenticationTimedOut) {
            ++expired;
            GAMENET_TEST_ASSERT(accepted == 2 && expired == 1);
            // Insert before the driver posts its zero-delay continuation.
            // The next timer batch extracts both before public cancel closes.
            base.runAfter(0ms, [&] {
                // Leave only the independent control for the post-quit probe.
                GAMENET_TEST_ASSERT(base.tryCancel(watchdog) == PostResult::Accepted);
                base.quit();
                server.reset();
            });
        }
    });
    server->start();
    const auto first = gamenet::test::connectTestClient(server->listenAddress());
    const auto second = gamenet::test::connectTestClient(server->listenAddress());
    base.loop();
    gamenet::test::closeTestSocket(first);
    gamenet::test::closeTestSocket(second);
    GAMENET_TEST_ASSERT(!server && expired == 1 && extracted >= 2);
    GAMENET_TEST_ASSERT(base.attachedLifecycleNodeCount() == 0);

    // Batch size includes cancelled entries. Check the periodic driver
    // separately, even if a residual callback would just reject a weak token.
    std::size_t postQuit = 0;
    base.setEventLoopMetricCallback([&](const EventLoopMetricSample& sample) {
        if (sample.event == EventLoopMetricEvent::TimersDrained) {
            postQuit += sample.drainedWork;
        }
    });
    const auto now = gamenet::base::now();
    detail::EventLoopActiveBatchHarness::runExpiredTimers(base, now + 1min);
    GAMENET_TEST_ASSERT(postQuit == 0 && controls == 0);
    detail::EventLoopActiveBatchHarness::runExpiredTimers(base, now + 2h);
    GAMENET_TEST_ASSERT(postQuit == 1 && controls == 1 && expired == 1);
    base.setEventLoopMetricCallback({});
}

}  // namespace

int main() {
    verifyPeerReadContract();
    verifyDeferredTimeoutDestruction();
    verifyDeadlineBatchAtQuit();
    verifyExpiry(ExpiryPoint::Queued);
    verifyExpiry(ExpiryPoint::BeforePublication);
    verifyExpiry(ExpiryPoint::ReentrantStop);
    verifyExpiry(ExpiryPoint::StopAfterRollback);
}
