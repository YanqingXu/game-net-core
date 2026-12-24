// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "gamenet/core/net/EventLoop.h"
#include "gamenet/core/net/TcpConnection.h"
#include "gamenet/core/net/TcpServer.h"

#ifdef _WIN32
#include "../../../src/core/net/platform/IocpTcpTransport.h"
#endif
#include "support/ClientSocket.h"
#include "support/LoopTest.h"
#include "support/TestAssert.h"

#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <string_view>
#include <thread>
#include <utility>

using namespace std::chrono_literals;

namespace {

using namespace gamenet::net;

constexpr std::string_view first = "queued-first";
constexpr std::string_view last = "tail";
#ifdef _WIN32
constexpr std::string_view segment = "already-submitted";
constexpr std::size_t chunk = 3;
#endif

enum class CloseAt {
    BeforeDispatch,
    InSameBatch,
#ifdef _WIN32
    WithPendingWrite,
    AtPartialCompletion,
#endif
};

void checkBudgets(const TcpServer& server, const TcpConnection& conn,
                  std::size_t pending, std::size_t peak) {
    const auto stats = server.outputMemoryStats();
    GAMENET_TEST_ASSERT(stats.loops.size() == 1);
    GAMENET_TEST_ASSERT(stats.global.has_value());
    GAMENET_TEST_ASSERT(conn.pendingOutputBytes() == pending);
    for (const auto& scope : {conn.outputMemorySnapshot(), stats.loops.front(),
                              stats.server, *stats.global}) {
        GAMENET_TEST_ASSERT(scope.pendingBytes == pending);
        GAMENET_TEST_ASSERT(scope.peakPendingBytes == peak);
        GAMENET_TEST_ASSERT(scope.rejectedReservations == 0);
    }
}

void forceFromProducer(TcpConnection& conn) {
    std::thread producer([&] {
        GAMENET_TEST_ASSERT(conn.tryForceClose() == PostResult::Accepted);
    });
    producer.join();
    // Still inside the same owner callback, before the next lifecycle visit.
    GAMENET_TEST_ASSERT(conn.closePhase() == TcpConnectionClosePhase::Open);
    GAMENET_TEST_ASSERT(conn.trySend("late") == TcpSendResult::Closed);
#ifdef _WIN32
    detail::injectNextIocpWriteSubmissionErrorForTesting(WSAENOBUFS);
#endif
}

#ifdef _WIN32
// The transport invokes this hook on the owner just before handleWrite().
thread_local std::function<void()> onFirstWrite;

void onCompletion(IocpOperationKind kind, int error) noexcept {
    if (kind == IocpOperationKind::Write) {
        GAMENET_TEST_ASSERT(error == 0);
        GAMENET_TEST_ASSERT(onFirstWrite);
        std::exchange(onFirstWrite, {})();
    }
}
#endif

void verify(CloseAt when) {
    EventLoop loop;
    TcpServer server(&loop, InetAddress(0, true), "force-close-queued-output");
    TcpServerOutputMemoryOptions options;
    options.global = std::make_shared<TcpOutputMemoryBudget>();
    server.setOutputMemoryOptions(options);
    TcpConnectionPtr connection;
    TcpServerStopFuture stopped;
    int disconnected = 0;
    int checkpoints = 0;
    std::size_t buffered = 0;
    std::size_t peak = first.size() + last.size();
    auto reason = TcpConnectionCloseReason::ForcedShutdown;
#ifdef _WIN32
    detail::resetIocpTcpTransportFaultsForTesting();
    detail::setIocpWriteChunkLimitForTesting(chunk);
    if (when == CloseAt::WithPendingWrite || when == CloseAt::AtPartialCompletion) {
        buffered = segment.size();
        peak = when == CloseAt::WithPendingWrite ? peak + buffered : buffered;
    }
#endif

    auto checkDispatch = [&](std::size_t remaining) {
        ++checkpoints;
        GAMENET_TEST_ASSERT(connection->closeInfo().has_value());
        GAMENET_TEST_ASSERT(connection->closeInfo()->nativeError == 0);
        checkBudgets(server, *connection, buffered + remaining, peak);
#ifdef _WIN32
        if (when != CloseAt::InSameBatch) {
            GAMENET_TEST_ASSERT(connection->closePhase() ==
                                TcpConnectionClosePhase::CompletionDraining);
        }
        GAMENET_TEST_ASSERT(detail::iocpCurrentBufferedWriteBytesForTesting() == buffered);
        GAMENET_TEST_ASSERT(detail::iocpPeakBufferedWriteBytesForTesting() == buffered);
#endif
    };

    server.setWriteCompleteCallback([](const TcpConnectionPtr&) {
        GAMENET_TEST_FAIL("discarded output reported write completion");
    });
    server.setConnectionCallback([&](const TcpConnectionPtr& conn) {
        GAMENET_TEST_ASSERT(loop.isInLoopThread());
        if (!conn->connected()) {
            ++disconnected;
            GAMENET_TEST_ASSERT(conn->closePhase() == TcpConnectionClosePhase::Closed);
            GAMENET_TEST_ASSERT(conn->closeInfo()->reason == reason);
            GAMENET_TEST_ASSERT(conn->closeInfo()->nativeError == 0);
            return;
        }
        connection = conn;
        // The timer runs before this turn's functor batch. No completion can
        // dispatch between owner close and the two queued payloads below.
        loop.runAfter(0ms, [&] {
#ifdef _WIN32
            if (when == CloseAt::AtPartialCompletion) {
                onFirstWrite = [&] {
                    forceFromProducer(*connection);
                    loop.queueInLoop([&] {
                        // Progress was charged before the owner canceled the
                        // pending read. Only the unwritten suffix remains.
                        ++checkpoints;
                        GAMENET_TEST_ASSERT(connection->closePhase() ==
                                            TcpConnectionClosePhase::CompletionDraining);
                        checkBudgets(server, *connection, segment.size() - chunk, peak);
                        GAMENET_TEST_ASSERT(detail::iocpCurrentBufferedWriteBytesForTesting() ==
                                            segment.size() - chunk);
                    });
                };
                detail::setIocpCompletionObserverForTesting(&onCompletion);
            }
            if (buffered != 0) {
                GAMENET_TEST_ASSERT(connection->trySend(segment) == TcpSendResult::Accepted);
                GAMENET_TEST_ASSERT(detail::iocpWriteSubmissionCountForTesting() == 1);
                checkBudgets(server, *connection, buffered, buffered);
                if (when == CloseAt::AtPartialCompletion) {
                    return;
                }
            }
#endif
            if (when == CloseAt::InSameBatch) {
                loop.queueInLoop([&] { forceFromProducer(*connection); });
            }
            std::thread producer([&] {
                GAMENET_TEST_ASSERT(connection->trySend(first) == TcpSendResult::Accepted);
                loop.queueInLoop([&] { checkDispatch(last.size()); });
                GAMENET_TEST_ASSERT(connection->trySend(last) == TcpSendResult::Accepted);
            });
            producer.join();
            checkBudgets(server, *connection, peak, peak);
            loop.queueInLoop([&] { checkDispatch(0); });
            if (when == CloseAt::InSameBatch) {
                return;
            }
            if (buffered != 0) {
                connection->shutdown();
                reason = TcpConnectionCloseReason::GracefulShutdown;
            }
            connection->forceClose();
            GAMENET_TEST_ASSERT(connection->socketClosed());
            GAMENET_TEST_ASSERT(connection->trySend("late") == TcpSendResult::Closed);
            checkBudgets(server, *connection, peak, peak);
#ifdef _WIN32
            // A failed submit would not increment the successful submit counter.
            detail::injectNextIocpWriteSubmissionErrorForTesting(WSAENOBUFS);
#endif
        });
    });
    server.start();
    const auto peer = gamenet::test::connectTestClient(server.listenAddress());
    loop.runEvery(1ms, [&] {
        if (!disconnected) {
            return;
        }
        if (!stopped.valid()) {
            stopped = server.stopGracefully({1s});
        }
        if (stopped.wait_for(0ms) == std::future_status::ready) {
            loop.quit();
        }
    });
    gamenet::test::runLoopWithTimeout(loop, 5s, "forced output did not retire");
    gamenet::test::closeTestSocket(peer);
    GAMENET_TEST_ASSERT(disconnected == 1);
    GAMENET_TEST_ASSERT(server.admissionStats().activeConnections == 0);
    checkBudgets(server, *connection, 0, peak);
#ifdef _WIN32
    GAMENET_TEST_ASSERT(detail::iocpWriteSubmissionCountForTesting() == (buffered ? 1u : 0u));
    GAMENET_TEST_ASSERT(detail::iocpCurrentBufferedWriteBytesForTesting() == 0);
    GAMENET_TEST_ASSERT(detail::iocpCurrentWriteSegmentCountForTesting() == 0);
    GAMENET_TEST_ASSERT(!onFirstWrite);
    const bool partial = when == CloseAt::AtPartialCompletion;
    GAMENET_TEST_ASSERT(detail::iocpPartialWriteCompletionCountForTesting() == (partial ? 1u : 0u));
    GAMENET_TEST_ASSERT(checkpoints == (partial ? 1 : 2));
    detail::resetIocpTcpTransportFaultsForTesting();
#else
    GAMENET_TEST_ASSERT(checkpoints == 2);
#endif
}

}  // namespace

int main() {
    verify(CloseAt::BeforeDispatch);
    verify(CloseAt::InSameBatch);
#ifdef _WIN32
    verify(CloseAt::WithPendingWrite);
    verify(CloseAt::AtPartialCompletion);
#endif
}
