// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

// Run as documented in docs/development/2026-12-01-uring-zero-progress.md.
#include "gamenet/core/net/EventLoop.h"
#include "gamenet/experimental/io_uring/IoUringEventLoopPump.h"
#include "../../support/TestAssert.h"

#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <iostream>
#include <memory>
#include <string_view>

namespace uring = gamenet::experimental::io_uring;

int main(int argc, char** argv) {
    GAMENET_TEST_ASSERT(argc == 2);
    const std::string_view mode{argv[1]};
    const bool injected = mode == "zero";
    GAMENET_TEST_ASSERT(injected || mode == "control");

    std::array<int, 2> sockets{};
    GAMENET_TEST_ASSERT(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets.data()) == 0);
    gamenet::net::EventLoop loop;
    uring::IoUringEventLoopPump* owner = nullptr;
    uring::IoUringOperationIdentity seed, send, receive;
    auto sendLease = std::make_shared<int>(1);
    auto receiveLease = std::make_shared<int>(2);
    const std::weak_ptr<int> sendLifetime = sendLease, receiveLifetime = receiveLease;
    unsigned seedNotices = 0, sendNotices = 0, receiveNotices = 0, stoppedCalls = 0;

    uring::IoUringEventLoopPump pump(&loop, {
        .engine = {.entries = 2, .maxOperations = 2, .maxCompletionsPerWait = 2,
                   .maxBytesPerOperation = 8, .maxOwnedBytes = 16},
        .maxNoticesPerTurn = 1,
    }, [&](uring::IoUringCompletionNotice& notice) {
        if (notice.identity() == seed) {
            ++seedNotices;
            GAMENET_TEST_ASSERT(notice.status() == uring::IoUringCompletionStatus::Succeeded);
            GAMENET_TEST_ASSERT(notice.payload() == "a");
            const auto first = owner->enqueueSend(sockets[0], "b", sendLease);
            const auto second = owner->enqueueRecv(sockets[0], 1, receiveLease);
            GAMENET_TEST_ASSERT(first.result == uring::IoUringSubmissionResult::Accepted);
            GAMENET_TEST_ASSERT(second.result == uring::IoUringSubmissionResult::Accepted);
            send = first.identity;
            receive = second.identity;
            sendLease.reset();
            receiveLease.reset();
            GAMENET_TEST_ASSERT(!sendLifetime.expired() && !receiveLifetime.expired());
            if (!injected) owner->beginQuiesce();
            // In the zero run only the short submit can have activated quiesce.
            GAMENET_TEST_ASSERT(owner->metrics().quiesceActivations == 1);
            GAMENET_TEST_ASSERT(owner->enqueueSend(sockets[0], "c").result ==
                                uring::IoUringSubmissionResult::RejectedQuiescing);
        } else if (notice.identity() == send) {
            ++sendNotices;
            GAMENET_TEST_ASSERT(!sendLifetime.expired());
            GAMENET_TEST_ASSERT(notice.kind() == uring::IoUringOperationKind::Send);
            if (notice.status() == uring::IoUringCompletionStatus::Succeeded) {
                char received{};
                GAMENET_TEST_ASSERT(notice.bytesTransferred() == 1);
                GAMENET_TEST_ASSERT(::recv(sockets[1], &received, 1, MSG_DONTWAIT) == 1);
                GAMENET_TEST_ASSERT(received == 'b');
            } else {
                GAMENET_TEST_ASSERT(notice.status() == uring::IoUringCompletionStatus::Cancelled);
            }
        } else {
            ++receiveNotices;
            GAMENET_TEST_ASSERT(notice.identity() == receive && !receiveLifetime.expired());
            GAMENET_TEST_ASSERT(notice.kind() == uring::IoUringOperationKind::Receive);
            GAMENET_TEST_ASSERT(notice.status() == uring::IoUringCompletionStatus::Cancelled);
        }
    }, [&](const uring::IoUringEventLoopPumpStopSummary&) {
        ++stoppedCalls;
        GAMENET_TEST_ASSERT(seedNotices == 1 && sendNotices == 1 && receiveNotices == 1);
        GAMENET_TEST_ASSERT(sendLifetime.expired() && receiveLifetime.expired());
        loop.quit();
    });
    owner = &pump;
    const auto initial = pump.enqueueRecv(sockets[0], 1);
    GAMENET_TEST_ASSERT(initial.result == uring::IoUringSubmissionResult::Accepted);
    seed = initial.identity;
    GAMENET_TEST_ASSERT(::send(sockets[1], "a", 1, MSG_NOSIGNAL) == 1);
    loop.loop();
    const auto summary = pump.stopFuture().get();
    GAMENET_TEST_ASSERT(stoppedCalls == 1);
    GAMENET_TEST_ASSERT(summary.result == (injected ? uring::IoUringEventLoopPumpStopResult::DrainedAfterFailure
                                                    : uring::IoUringEventLoopPumpStopResult::Drained));
    GAMENET_TEST_ASSERT(summary.pump.driveFailures == (injected ? 1U : 0U));
    GAMENET_TEST_ASSERT(summary.pump.consumerFailures == 0);
    const auto& engine = summary.engine;
    GAMENET_TEST_ASSERT(engine.operationsAccepted == 3 && engine.terminalNotices == 3);
    GAMENET_TEST_ASSERT(engine.cancelRequests == engine.cancelCqes && engine.cancelCqes > 0);
    GAMENET_TEST_ASSERT(engine.activeOperations == 0 && engine.pendingSubmissions == 0);
    GAMENET_TEST_ASSERT(engine.pendingCancelCompletions == 0 && engine.readyNotices == 0);
    GAMENET_TEST_ASSERT(engine.ownedBytes == 0 && engine.staleCqes == 0);
    ::close(sockets[0]);
    ::close(sockets[1]);
    std::cout << "mode=" << mode << " drive_failures=" << summary.pump.driveFailures
              << " accepted=" << engine.operationsAccepted << " notices=" << engine.terminalNotices
              << " cancel_cqes=" << engine.cancelCqes << " stopped=" << stoppedCalls
              << " owned_bytes=" << engine.ownedBytes << '\n';
}
