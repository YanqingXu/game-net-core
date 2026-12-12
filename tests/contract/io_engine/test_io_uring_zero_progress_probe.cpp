// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

// IOE-X2, intents/modules/io_uring_experimental_package.intent.md and
// rules/testing_rules.md. The standalone control/zero modes still support
// external injection as in docs/development/2026-12-01-uring-zero-progress.md.
#include "gamenet/core/net/Channel.h"
#include "gamenet/core/net/EventLoop.h"
#include "gamenet/experimental/io_uring/IoUringEventLoopPump.h"
#include "../../support/TestAssert.h"

#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <ctime>
#include <functional>
#include <iostream>
#include <memory>
#include <string_view>

namespace uring = gamenet::experimental::io_uring;
using namespace std::chrono_literals;

namespace {

using Clock = std::chrono::steady_clock;
constexpr auto scenarios = std::to_array<std::string_view>({
    "control", "zero",
#ifdef GAMENET_TEST_IO_URING_SUBMIT
    "sustained-zero", "partial-error", "cancel-error", "quit-error",
    "interrupt", "sustained-interrupt",
#endif
});

#ifdef GAMENET_TEST_IO_URING_SUBMIT
std::chrono::nanoseconds ownerCpu() {
    timespec time{};
    GAMENET_TEST_ASSERT(::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time) == 0);
    return std::chrono::seconds(time.tv_sec) + std::chrono::nanoseconds(time.tv_nsec);
}
#endif

// Arm only at the intended callback boundary. A positive result always comes
// from the real kernel, including the first SQE of the partial submission.
struct SubmissionFault {
    std::string_view mode;
    std::function<void()> checkPending;
    Clock::time_point started{};
    Clock::duration elapsed{};
    std::chrono::nanoseconds cpu{};
    unsigned failures{};
    bool prefixSubmitted{};
    bool prefixDelivered{};
    bool timerRan{};

    bool waitsForTimer() const {
        return mode == "sustained-zero" || mode == "sustained-interrupt";
    }

    bool recovered() const {
        if (mode == "zero" || mode == "interrupt") return failures == 1;
        if (failures < 4) return false;
        if (waitsForTimer()) return timerRan;
        if (mode == "partial-error") return prefixDelivered;
        if (mode == "quit-error") return Clock::now() - started >= 40ms;
        return true;
    }
};

SubmissionFault* activeFault = nullptr;  // One owner, one ring per scenario.

}  // namespace

#ifdef GAMENET_TEST_IO_URING_SUBMIT
namespace gamenet::experimental::io_uring {

long submitForTesting(int ringFd, unsigned requested) {
    const auto submit = [ringFd](unsigned count) {
        return ::syscall(__NR_io_uring_enter, ringFd, count, 0U, 0U, nullptr, 0U);
    };
    if (!activeFault) return submit(requested);
    auto& fault = *activeFault;
    if (fault.mode == "partial-error" && !fault.prefixSubmitted) {
        GAMENET_TEST_ASSERT(requested == 2);
        const auto consumed = submit(1);
        GAMENET_TEST_ASSERT(consumed == 1);
        fault.prefixSubmitted = true;
        return consumed;
    }
    GAMENET_TEST_ASSERT(requested == (fault.prefixSubmitted || fault.mode == "cancel-error" ? 1U : 2U));
    fault.checkPending();
    if (fault.failures == 0) {
        fault.started = Clock::now();
        fault.cpu = ownerCpu();
    }
    if (fault.recovered()) {
        activeFault = nullptr;
        fault.elapsed = Clock::now() - fault.started;
        fault.cpu = ownerCpu() - fault.cpu;
        return submit(requested);
    }
    ++fault.failures;
    if (fault.mode == "zero" || fault.mode == "sustained-zero") return 0;
    errno = fault.mode == "interrupt" || fault.mode == "sustained-interrupt" ? EINTR : EIO;
    return -1;
}

}  // namespace gamenet::experimental::io_uring
#endif

namespace {

void run(std::string_view mode) {
    const bool expectFailure = mode != "control" && mode != "interrupt";
    SubmissionFault fault{.mode = mode, .checkPending = {}};

    std::array<int, 2> sockets{};
    GAMENET_TEST_ASSERT(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets.data()) == 0);
    gamenet::net::EventLoop loop;
    uring::IoUringEventLoopPump* owner = nullptr;
    uring::IoUringOperationIdentity seed, send, receive;
    auto sendLease = std::make_shared<int>(1);
    auto receiveLease = std::make_shared<int>(2);
    const std::weak_ptr<int> sendLifetime = sendLease, receiveLifetime = receiveLease;
    unsigned seedNotices = 0, sendNotices = 0, receiveNotices = 0, stoppedCalls = 0;
    fault.checkPending = [&] {
        GAMENET_TEST_ASSERT(loop.isInLoopThread() && !owner->stopped() && stoppedCalls == 0);
        GAMENET_TEST_ASSERT(owner->stopFuture().wait_for(0s) == std::future_status::timeout);
        GAMENET_TEST_ASSERT(!receiveLifetime.expired() && receiveNotices == 0);
        GAMENET_TEST_ASSERT(sendNotices == 1 || !sendLifetime.expired());
        if (mode == "quit-error" && fault.failures >= 2) {
            GAMENET_TEST_ASSERT(loop.phase() == gamenet::net::EventLoopPhase::Quiescing);
        }
    };

    // Keep another stream and two independent scheduling lanes ready while
    // the Pump is failing. Recovery depends on the owner's timer advancing.
    std::array<int, 2> neighbor{};
    GAMENET_TEST_ASSERT(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, neighbor.data()) == 0);
    gamenet::net::Channel channel(&loop, neighbor[0]);
    bool readRan = false, taskRan = false;
    channel.setReadCallback([&](auto) {
        fault.checkPending();
        char byte{};
        GAMENET_TEST_ASSERT(::recv(neighbor[0], &byte, 1, MSG_DONTWAIT) == 1 && byte == 'n');
        readRan = true;
    });
    channel.enableReading();

    uring::IoUringEventLoopPump pump(&loop, {
        .engine = {.entries = 2, .maxOperations = 2, .maxCompletionsPerWait = 2,
                   .maxBytesPerOperation = 8, .maxOwnedBytes = 16},
        .maxNoticesPerTurn = 1,
    }, [&](uring::IoUringCompletionNotice& notice) {
        GAMENET_TEST_ASSERT(loop.isInLoopThread());
        if (notice.identity() == seed) {
            ++seedNotices;
            GAMENET_TEST_ASSERT(notice.status() == uring::IoUringCompletionStatus::Succeeded);
            GAMENET_TEST_ASSERT(notice.payload() == "a");
            const auto first = owner->enqueueSend(sockets[0], "b", sendLease);
#ifdef GAMENET_TEST_IO_URING_SUBMIT
            if (mode != "control" && mode != "cancel-error") activeFault = &fault;
#endif
            const auto second = owner->enqueueRecv(sockets[0], 1, receiveLease);
            GAMENET_TEST_ASSERT(first.result == uring::IoUringSubmissionResult::Accepted);
            GAMENET_TEST_ASSERT(second.result == uring::IoUringSubmissionResult::Accepted);
            send = first.identity;
            receive = second.identity;
            sendLease.reset();
            receiveLease.reset();
            GAMENET_TEST_ASSERT(!sendLifetime.expired() && !receiveLifetime.expired());
            if (!expectFailure) {
                GAMENET_TEST_ASSERT(owner->metrics().quiesceActivations == 0);
                owner->beginQuiesce();
            }
            if (mode == "cancel-error") {
                activeFault = &fault;
                GAMENET_TEST_ASSERT(owner->cancel(receive) == uring::IoUringCancelResult::Accepted);
            }
            if (fault.waitsForTimer()) {
                GAMENET_TEST_ASSERT(::send(neighbor[1], "n", 1, MSG_NOSIGNAL) == 1);
                loop.queueInLoop([&] { fault.checkPending(); taskRan = true; });
                loop.runAfter(40ms, [&] { fault.checkPending(); fault.timerRan = true; });
            }
            if (mode == "quit-error") loop.quit();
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
                if (fault.prefixSubmitted) {
                    GAMENET_TEST_ASSERT(activeFault == &fault);
                    fault.prefixDelivered = true;
                }
            } else {
                GAMENET_TEST_ASSERT(notice.status() == uring::IoUringCompletionStatus::Cancelled);
            }
        } else {
            ++receiveNotices;
            GAMENET_TEST_ASSERT(notice.identity() == receive && !receiveLifetime.expired());
            GAMENET_TEST_ASSERT(notice.kind() == uring::IoUringOperationKind::Receive);
            GAMENET_TEST_ASSERT(notice.status() == uring::IoUringCompletionStatus::Cancelled);
        }
    }, [&](const uring::IoUringEventLoopPumpStopSummary& stopped) {
        ++stoppedCalls;
        GAMENET_TEST_ASSERT(activeFault == nullptr && owner->stopped());
        GAMENET_TEST_ASSERT(owner->stopFuture().wait_for(0s) == std::future_status::timeout);
        GAMENET_TEST_ASSERT(stopped.engine.activeOperations == 0 && stopped.engine.pendingSubmissions == 0);
        GAMENET_TEST_ASSERT(stopped.engine.pendingCancelCompletions == 0 && stopped.engine.readyNotices == 0);
        GAMENET_TEST_ASSERT(stopped.engine.ownedBytes == 0 && loop.attachedLifecycleNodeCount() == 0);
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
    GAMENET_TEST_ASSERT(loop.phase() == gamenet::net::EventLoopPhase::Shutdown);
    GAMENET_TEST_ASSERT(pump.stopFuture().wait_for(0s) == std::future_status::ready);
    const auto summary = pump.stopFuture().get();
    GAMENET_TEST_ASSERT(stoppedCalls == 1);
    GAMENET_TEST_ASSERT(summary.result == (expectFailure
        ? uring::IoUringEventLoopPumpStopResult::DrainedAfterFailure
        : uring::IoUringEventLoopPumpStopResult::Drained));
    GAMENET_TEST_ASSERT(summary.pump.quiesceActivations == 1 && summary.pump.maxConsumerDepth == 1);
    GAMENET_TEST_ASSERT((summary.pump.driveFailures != 0) == expectFailure);
    if (mode == "zero") GAMENET_TEST_ASSERT(summary.pump.driveFailures == 1);
#ifdef GAMENET_TEST_IO_URING_SUBMIT
    if (mode == "interrupt") GAMENET_TEST_ASSERT(fault.failures == 1);
    else if (mode == "sustained-interrupt") GAMENET_TEST_ASSERT(summary.pump.driveFailures * 8 == fault.failures);
    else GAMENET_TEST_ASSERT(summary.pump.driveFailures == fault.failures);
    GAMENET_TEST_ASSERT(fault.prefixSubmitted == (mode == "partial-error"));
    GAMENET_TEST_ASSERT(fault.prefixDelivered == fault.prefixSubmitted);
    if (expectFailure && mode != "zero") GAMENET_TEST_ASSERT(fault.failures >= 4);
    if (fault.waitsForTimer()) GAMENET_TEST_ASSERT(readRan && taskRan && fault.timerRan);
#endif
    GAMENET_TEST_ASSERT(summary.pump.consumerFailures == 0);
    const auto& engine = summary.engine;
    GAMENET_TEST_ASSERT(engine.operationsAccepted == 3 && engine.terminalNotices == 3);
    GAMENET_TEST_ASSERT(engine.cancelRequests == engine.cancelCqes && engine.cancelCqes > 0);
    GAMENET_TEST_ASSERT(engine.activeOperations == 0 && engine.pendingSubmissions == 0);
    GAMENET_TEST_ASSERT(engine.pendingCancelCompletions == 0 && engine.readyNotices == 0);
    GAMENET_TEST_ASSERT(engine.ownedBytes == 0 && engine.staleCqes == 0);
    char extra{};
    GAMENET_TEST_ASSERT(::recv(sockets[1], &extra, 1, MSG_DONTWAIT) == -1 && errno == EAGAIN);
    channel.disableAll();
    channel.remove();
    ::close(neighbor[0]);
    ::close(neighbor[1]);
    ::close(sockets[0]);
    ::close(sockets[1]);
    std::cout << "mode=" << mode << " drive_failures=" << summary.pump.driveFailures
              << " injected=" << fault.failures
              << " turns=" << summary.pump.turns
              << " wall_us=" << std::chrono::duration_cast<std::chrono::microseconds>(fault.elapsed).count()
              << " owner_cpu_us=" << fault.cpu.count() / 1000
              << " accepted=" << engine.operationsAccepted << " notices=" << engine.terminalNotices
              << " cancel_cqes=" << engine.cancelCqes << " stopped=" << stoppedCalls
              << " owned_bytes=" << engine.ownedBytes << std::endl;
    if (fault.waitsForTimer() || mode == "quit-error") {
        // Bound work independently of host speed, allowing initial immediate
        // attempts and scheduling jitter on shared runners.
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(fault.elapsed).count();
        const auto limit = static_cast<std::uint64_t>(8 + 2 * ms);
        GAMENET_TEST_ASSERT(summary.pump.driveFailures <= limit);
        GAMENET_TEST_ASSERT(fault.failures <= 8 * limit);
    }
}

}  // namespace

int main(int argc, char** argv) {
#ifdef GAMENET_TEST_IO_URING_SUBMIT
    if (argc == 1) {
        for (auto mode : scenarios) run(mode);
        return 0;
    }
#endif
    GAMENET_TEST_ASSERT(argc == 2);
    const std::string_view mode{argv[1]};
    GAMENET_TEST_ASSERT(std::ranges::find(scenarios, mode) != scenarios.end());
    run(mode);
}
