// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "gamenet/core/net/Acceptor.h"
#include "gamenet/core/net/Connector.h"
#include "gamenet/core/net/ConnectorOptions.h"
#include "gamenet/core/net/EventLoop.h"
#include "gamenet/core/net/InetAddress.h"
#include "gamenet/core/net/SocketsOps.h"

#include "support/LoopTest.h"
#include "support/TestAssert.h"
#include "../../../src/core/net/detail/EventLoopActiveBatchHarness.h"
#ifdef _WIN32
#include "../../../src/core/net/detail/EventLoopIocpAssociationHarness.h"
#endif

#include <chrono>
#include <memory>
#include <memory_resource>

using namespace std::chrono_literals;

namespace {

using namespace gamenet::net;

// CR0, connector.intent.md and ownership_rules.md. Observe the timer after
// the event callback has returned, while its deadline is still far away.
enum class Backoff { Supersede, StopAfterQuit, DropOwner, ReentrantStop };

// An orphaned weak timer capture lets the Connector destruct but retains
// its shared control block. Count only this allocation, never process RSS.
class ConnectorStorage final : public std::pmr::memory_resource {
public:
    std::size_t outstanding = 0;

private:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override {
        void* memory = std::pmr::new_delete_resource()->allocate(bytes, alignment);
        ++outstanding;
        return memory;
    }
    void do_deallocate(void* memory, std::size_t bytes, std::size_t alignment) override {
        --outstanding;
        std::pmr::new_delete_resource()->deallocate(memory, bytes, alignment);
    }
    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
        return this == &other;
    }
};

void verifyBackoffRetirement(Backoff action) {
    ConnectorStorage storage;
    EventLoop loop;
    Acceptor target(&loop, InetAddress(0, true), true);
    ConnectorOptions options;
    options.enableRetry = true;
    options.initRetryDelay = options.maxRetryDelay = 1h;
    options.connectTimeout = 50ms;
    auto connector = std::allocate_shared<Connector>(
        std::pmr::polymorphic_allocator<Connector>(&storage), &loop, target.listenAddress(), options);
    GAMENET_TEST_ASSERT(storage.outstanding > 0);
    std::weak_ptr<Connector> observer = connector;
    int attempts = 0;
    int decisions = 0;
    connector->setConnectorEventCallback([&](const InetAddress&, ConnectorEvent event) {
        GAMENET_TEST_ASSERT(loop.isInLoopThread());
        if (event == ConnectorEvent::ConnectAttempt) ++attempts;
        if (event != ConnectorEvent::RetryScheduled) return;
        ++decisions;
        if (action == Backoff::ReentrantStop) connector->stop();
        loop.queueInLoop([&] {
            GAMENET_TEST_ASSERT(connector->state() == Connector::kDisconnected);
            if (action == Backoff::Supersede && decisions == 1) {
                connector->start();
                return;
            }
            if (action == Backoff::StopAfterQuit) loop.quit();
            if (action == Backoff::Supersede || action == Backoff::StopAfterQuit) connector->stop();
            connector.reset();
            GAMENET_TEST_ASSERT(observer.expired());
            loop.quit();
        });
    });
    connector->start();
    gamenet::test::runLoopWithTimeout(loop, 5s, "no retry decision at bound target");
    GAMENET_TEST_ASSERT(attempts == (action == Backoff::Supersede ? 2 : 1));
    GAMENET_TEST_ASSERT(attempts == decisions && observer.expired());
    observer.reset();
    GAMENET_TEST_ASSERT(storage.outstanding == 0);
    GAMENET_TEST_ASSERT(loop.callbackExceptionCount() == 0);
}

void verifyTimeoutRetirement() {
    EventLoop loop;
    Acceptor target(&loop, InetAddress(0, true), true);
    ConnectorOptions options;
    options.connectTimeout = 1h;
    auto connector = std::make_shared<Connector>(&loop, target.listenAddress(), options);
    std::weak_ptr<Connector> observer = connector;
    // No backend dispatch can intervene between submission and stop.
    loop.runAfter(0ms, [&] {
        connector->start();
        GAMENET_TEST_ASSERT(connector->state() == Connector::kConnecting);
        loop.quit();
        connector->stop();
        connector.reset();
    });
    loop.loop();
    // Windows may hold the cancellation guard until its completion drains.
    GAMENET_TEST_ASSERT(observer.expired());
    GAMENET_TEST_ASSERT(loop.callbackExceptionCount() == 0);
}

void verifyTimeoutDecision(bool quitOnTimeout) {
    EventLoop loop;
    Acceptor target(&loop, InetAddress(0, true), true);
    ConnectorOptions options;
    options.connectTimeout = 1h;
    auto connector = std::make_shared<Connector>(&loop, target.listenAddress(), options);
    int timeouts = 0;
    int terminal = 0;
    connector->setConnectorEventCallback([&](const InetAddress&, ConnectorEvent event) {
        if (event == ConnectorEvent::ConnectTimeout) {
            ++timeouts;
            if (quitOnTimeout) loop.quit();
        } else if (event == ConnectorEvent::TerminalFailure) {
            ++terminal;
            GAMENET_TEST_ASSERT(loop.phase() == EventLoopPhase::Running);
            loop.quit();
        } else {
            GAMENET_TEST_ASSERT(event == ConnectorEvent::ConnectAttempt);
        }
    });
    connector->start();
    GAMENET_TEST_ASSERT(connector->state() == Connector::kConnecting);
    // Expire the actual timeout before either backend can consume readiness.
    detail::EventLoopActiveBatchHarness::runExpiredTimers(loop, gamenet::base::now() + 2h);
    GAMENET_TEST_ASSERT(timeouts == 1);
#ifdef _WIN32
    using Iocp = detail::EventLoopIocpAssociationHarness;
    GAMENET_TEST_ASSERT(Iocp::outstandingCompletionCount(loop) == 1);
    GAMENET_TEST_ASSERT(Iocp::retainedCompletionCount(loop) == 1);
#endif
    loop.loop();
    GAMENET_TEST_ASSERT(terminal == (quitOnTimeout ? 0 : 1));
    GAMENET_TEST_ASSERT(connector->state() == Connector::kDisconnected);
    GAMENET_TEST_ASSERT(loop.callbackExceptionCount() == 0);
#ifdef _WIN32
    GAMENET_TEST_ASSERT(Iocp::outstandingCompletionCount(loop) == 0);
    GAMENET_TEST_ASSERT(Iocp::retainedCompletionCount(loop) == 0);
#endif
}

enum class Disable { InObserver, AfterRegistration };

void verifyRetryDecision(Disable when) {
    EventLoop loop;
    Acceptor target(&loop, InetAddress(0, true), true);
    ConnectorOptions options;
    options.enableRetry = true;
    options.initRetryDelay = options.maxRetryDelay = 1h;
    options.connectTimeout = 50ms;
    auto connector = std::make_shared<Connector>(&loop, target.listenAddress(), options);
    int attempts = 0;
    int decisions = 0;
    auto watchdog = loop.runAfter(5s, [] { GAMENET_TEST_FAIL("no retry decision"); });
    connector->setConnectorEventCallback([&](const InetAddress&, ConnectorEvent event) {
        if (event == ConnectorEvent::ConnectAttempt) {
            ++attempts;
            if (attempts == 2) {
                GAMENET_TEST_ASSERT(when == Disable::AfterRegistration && !connector->retryEnabled());
                connector->stop();
            }
        } else if (event == ConnectorEvent::RetryScheduled) {
            ++decisions;
            if (when == Disable::InObserver) {
                connector->setRetryEnabled(false);
            }
            // Advance past the retry deadline only after registration could
            // have committed. No sleep or backend timing distinguishes the cases.
            loop.queueInLoop([&] {
                loop.cancel(watchdog);
                connector->setRetryEnabled(false);
                detail::EventLoopActiveBatchHarness::runExpiredTimers(loop, gamenet::base::now() + 2h);
                connector->stop();
                loop.quit();
            });
        }
    });
    connector->start();
    loop.loop();
    GAMENET_TEST_ASSERT(decisions == 1 && loop.callbackExceptionCount() == 0);
    GAMENET_TEST_ASSERT(attempts == (when == Disable::InObserver ? 1 : 2));
}

#ifdef _WIN32
enum class AfterDequeue { Stop, ReplaceAndQuit, Replace };

void verifyDequeuedCancellation(AfterDequeue action) {
    using Iocp = detail::EventLoopIocpAssociationHarness;
    EventLoop loop;
    Acceptor target(&loop, InetAddress(0, true), true);
    ConnectorOptions options;
    options.connectTimeout = 1h;
    auto connector = std::make_shared<Connector>(&loop, target.listenAddress(), options);
    std::weak_ptr<Connector> observer = connector;
    int attempts = 0;
    bool observed = false;
    connector->setConnectorEventCallback([&](const auto&, ConnectorEvent event) {
        GAMENET_TEST_ASSERT(event == ConnectorEvent::ConnectAttempt);
        if (++attempts == 2) {
            GAMENET_TEST_ASSERT(action == AfterDequeue::Replace && observed);
            connector->stop();
            loop.quit();
        }
    });
    loop.setEventLoopMetricCallback([&](const EventLoopMetricSample& sample) {
        if (sample.event != EventLoopMetricEvent::IocpCompletionPacketsDrained ||
            observed || Iocp::outstandingCompletionCount(loop) != 0) return;
        // The terminal observer has run. The direct completion consumer has not.
        observed = true;
        if (action == AfterDequeue::Stop) {
            connector->stop();
        } else {
            connector->start();
        }
        GAMENET_TEST_ASSERT(attempts == 1);
        if (action != AfterDequeue::Replace) loop.quit();
    });
    connector->start();
    connector->stop();
    GAMENET_TEST_ASSERT(Iocp::outstandingCompletionCount(loop) == 1);
    gamenet::test::runLoopWithTimeout(loop, 5s, "missing cancellation packet");
    GAMENET_TEST_ASSERT(observed && loop.callbackExceptionCount() == 0);
    GAMENET_TEST_ASSERT(Iocp::outstandingCompletionCount(loop) == 0);
    GAMENET_TEST_ASSERT(Iocp::retainedCompletionCount(loop) == 0);
    GAMENET_TEST_ASSERT(attempts == (action == AfterDequeue::Replace ? 2 : 1));
    GAMENET_TEST_ASSERT(connector->state() == Connector::kDisconnected);
    connector.reset();
    GAMENET_TEST_ASSERT(observer.expired());
}
#endif

void verifyStopBeforeListen() {
    gamenet::net::EventLoop loop;
    gamenet::net::Acceptor acceptor(&loop, gamenet::net::InetAddress(0, true), true);

    gamenet::net::ConnectorOptions options;
    options.enableRetry = true;
    options.initRetryDelay = 100ms;
    options.maxRetryDelay = 100ms;
    options.connectTimeout = 50ms;

    auto connector = std::make_shared<gamenet::net::Connector>(&loop, acceptor.listenAddress(), options);

    bool retryScheduled = false;
    bool stopIssued = false;
    bool acceptorStartedAfterStop = false;
    bool connectedAfterStop = false;
    bool acceptedAfterStop = false;
    int connectAttemptCount = 0;

    acceptor.setNewConnectionCallback([&](gamenet::net::SocketFd sockfd, const gamenet::net::InetAddress&) {
        GAMENET_TEST_ASSERT(loop.isInLoopThread());
        acceptedAfterStop = true;
        gamenet::net::sockets::close(sockfd);
        GAMENET_TEST_ASSERT(false && "stale Connector retry reached Acceptor after stop");
    });

    connector->setNewConnectionCallback([&](gamenet::net::SocketFd sockfd) {
        GAMENET_TEST_ASSERT(loop.isInLoopThread());
        connectedAfterStop = true;
        gamenet::net::sockets::close(sockfd);
        GAMENET_TEST_ASSERT(false && "stale Connector retry delivered fd after stop");
    });

    connector->setConnectorEventCallback(
        [&](const gamenet::net::InetAddress&, gamenet::net::ConnectorEvent event) {
            GAMENET_TEST_ASSERT(loop.isInLoopThread());
            if (event == gamenet::net::ConnectorEvent::ConnectAttempt) {
                ++connectAttemptCount;
            }
            if (event != gamenet::net::ConnectorEvent::RetryScheduled || retryScheduled) {
                return;
            }

            retryScheduled = true;
            loop.runAfter(20ms, [&] {
                GAMENET_TEST_ASSERT(loop.isInLoopThread());
                // connector-retry-stop-cancels-pending-retry: stop() after a
                // retry timer is scheduled must prevent a later listener from
                // receiving a stale retry connection.
                stopIssued = true;
                connector->stop();
                acceptor.listen();
                acceptorStartedAfterStop = true;
            });
        });

    connector->start();

    loop.runAfter(500ms, [&] {
        GAMENET_TEST_ASSERT(loop.isInLoopThread());
        GAMENET_TEST_ASSERT(retryScheduled);
        GAMENET_TEST_ASSERT(stopIssued);
        GAMENET_TEST_ASSERT(acceptorStartedAfterStop);
        GAMENET_TEST_ASSERT(!connectedAfterStop);
        GAMENET_TEST_ASSERT(!acceptedAfterStop);
        GAMENET_TEST_ASSERT(connectAttemptCount == 1);
        GAMENET_TEST_ASSERT(connector->state() == gamenet::net::Connector::kDisconnected);
        acceptor.stop();
        loop.quit();
    });

    loop.loop();

    GAMENET_TEST_ASSERT(retryScheduled);
    GAMENET_TEST_ASSERT(stopIssued);
    GAMENET_TEST_ASSERT(acceptorStartedAfterStop);
    GAMENET_TEST_ASSERT(!connectedAfterStop);
    GAMENET_TEST_ASSERT(!acceptedAfterStop);
    GAMENET_TEST_ASSERT(connectAttemptCount == 1);
    GAMENET_TEST_ASSERT(connector->state() == gamenet::net::Connector::kDisconnected);
}

}  // namespace

int main() {
    verifyTimeoutRetirement();
    verifyBackoffRetirement(Backoff::Supersede);
    verifyBackoffRetirement(Backoff::StopAfterQuit);
    verifyBackoffRetirement(Backoff::DropOwner);
    verifyBackoffRetirement(Backoff::ReentrantStop);
    verifyRetryDecision(Disable::InObserver);
    verifyRetryDecision(Disable::AfterRegistration);
    verifyTimeoutDecision(false);
    verifyTimeoutDecision(true);
#ifdef _WIN32
    verifyDequeuedCancellation(AfterDequeue::Stop);
    verifyDequeuedCancellation(AfterDequeue::ReplaceAndQuit);
    verifyDequeuedCancellation(AfterDequeue::Replace);
#endif
    verifyStopBeforeListen();
}
