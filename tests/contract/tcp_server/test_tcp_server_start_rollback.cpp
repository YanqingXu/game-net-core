// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "gamenet/core/net/EventLoop.h"
#include "gamenet/core/net/TcpServer.h"

#include "../../../src/core/net/detail/EventLoopLifecycleRegistry.h"
#include "support/LoopTest.h"
#include "support/TestAssert.h"

#include <atomic>
#include <chrono>
#include <future>
#include <stdexcept>

using namespace std::chrono_literals;

namespace {

using namespace gamenet::net;

struct InitFailure {
    int attempt;
};

void finishStop(EventLoop& base, TcpServer& server) {
    auto stopped = server.stopGracefully({2s});
    base.runEvery(1ms, [&] {
        if (stopped.wait_for(0ms) == std::future_status::ready) {
            GAMENET_TEST_ASSERT(stopped.get().outcome == TcpServerStopOutcome::Drained);
            GAMENET_TEST_ASSERT(base.attachedLifecycleNodeCount() == 1);
            base.quit();
        }
    });
    gamenet::test::runLoopWithTimeout(base, 4s, "retry did not complete server stop");
}

void verifyZeroWorkerRollback() {
    EventLoop base(EventLoopOptions{.maxLifecycleNodes = 2});
    {
        TcpServer server(&base, InetAddress(0, true), "zero-worker-retry");
        int calls = 0;
        server.setThreadInitCallback([&](EventLoop* owner) {
            GAMENET_TEST_ASSERT(owner == &base && owner->isInLoopThread());
            GAMENET_TEST_ASSERT(base.attachedLifecycleNodeCount() == 2);
            if (++calls <= 3) {
                throw InitFailure{calls};
            }
        });

        // Exhaust capacity before registration. Rollback must not detach
        // either the unrelated node or the server's own stop source.
        const auto other = detail::EventLoopLifecycleRegistry::attach(base, [] {});
        try {
            server.start();
            GAMENET_TEST_FAIL("startup ignored exhausted lifecycle capacity");
        } catch (const std::length_error&) {
            GAMENET_TEST_ASSERT(calls == 0);
            GAMENET_TEST_ASSERT(base.attachedLifecycleNodeCount() == 2);
            GAMENET_TEST_ASSERT(server.outputMemoryStats().loops.empty());
        }
        detail::EventLoopLifecycleRegistry::detach(base, other);

        for (int attempt = 1; attempt <= 3; ++attempt) {
            try {
                server.start();
                GAMENET_TEST_FAIL("initializer failure did not reach start");
            } catch (const InitFailure& failure) {
                GAMENET_TEST_ASSERT(failure.attempt == attempt);
            }
            GAMENET_TEST_ASSERT(base.attachedLifecycleNodeCount() == 1);
            GAMENET_TEST_ASSERT(server.outputMemoryStats().loops.empty());
            GAMENET_TEST_ASSERT(server.connectionCount() == 0);
        }

        const auto previous = server.stopGracefully();
        GAMENET_TEST_ASSERT(previous.wait_for(0ms) == std::future_status::ready);
        GAMENET_TEST_ASSERT(previous.get().outcome == TcpServerStopOutcome::AlreadyStopped);
        server.start();
        server.start();
        GAMENET_TEST_ASSERT(calls == 4);
        GAMENET_TEST_ASSERT(server.outputMemoryStats().loops.size() == 1);
        GAMENET_TEST_ASSERT(base.attachedLifecycleNodeCount() == 2);
        finishStop(base, server);
        GAMENET_TEST_ASSERT(previous.get().outcome == TcpServerStopOutcome::AlreadyStopped);
    }
    GAMENET_TEST_ASSERT(base.attachedLifecycleNodeCount() == 0);
}

void verifyPartialWorkerRollback() {
    EventLoop base;
    std::atomic<int> calls{0};
    {
        TcpServer server(&base, InetAddress(0, true), "partial-worker-retry");
        server.setThreadNum(2);
        server.setThreadInitCallback([&](EventLoop* owner) {
            GAMENET_TEST_ASSERT(owner != &base && owner->isInLoopThread());
            if (++calls == 2) {
                throw InitFailure{2};
            }
        });
        try {
            server.start();
            GAMENET_TEST_FAIL("second worker initialization unexpectedly succeeded");
        } catch (const InitFailure& failure) {
            GAMENET_TEST_ASSERT(failure.attempt == 2);
        }
        GAMENET_TEST_ASSERT(base.attachedLifecycleNodeCount() == 1);
        GAMENET_TEST_ASSERT(server.outputMemoryStats().loops.empty());
        server.start();
        GAMENET_TEST_ASSERT(calls == 4);
        GAMENET_TEST_ASSERT(server.outputMemoryStats().loops.size() == 2);
        finishStop(base, server);
    }
    GAMENET_TEST_ASSERT(base.attachedLifecycleNodeCount() == 0);
}

void verifyInitStop() {
    EventLoop base(EventLoopOptions{.maxLifecycleNodes = 2});
    TcpServer server(&base, InetAddress(0, true), "stop-inside-init");
    TcpServerStopFuture observed;
    bool fail = true;
    server.setThreadInitCallback([&](EventLoop*) {
        observed = server.stopGracefully({2s});
        GAMENET_TEST_ASSERT(observed.wait_for(0ms) == std::future_status::timeout);
        if (fail) {
            throw InitFailure{1};
        }
    });
    try {
        server.start();
        GAMENET_TEST_FAIL("startup swallowed a re-entrant initializer failure");
    } catch (const InitFailure&) {
        GAMENET_TEST_ASSERT(base.attachedLifecycleNodeCount() == 1);
    }
    const auto old = observed;
    GAMENET_TEST_ASSERT(old.wait_for(0ms) == std::future_status::ready);
    GAMENET_TEST_ASSERT(old.get().outcome == TcpServerStopOutcome::AlreadyStopped);
    fail = false;
    server.start();
    finishStop(base, server);
    GAMENET_TEST_ASSERT(observed.get().outcome == TcpServerStopOutcome::Drained);
    GAMENET_TEST_ASSERT(old.get().outcome == TcpServerStopOutcome::AlreadyStopped);
}

}  // namespace

int main() {
    verifyZeroWorkerRollback();
    verifyPartialWorkerRollback();
    verifyInitStop();
}
