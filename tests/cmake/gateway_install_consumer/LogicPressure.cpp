// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Gateway.h"

#include <gamenet/core/net/EventLoopThread.h>

#include <algorithm>
#include <utility>

namespace gateway {
namespace {

using game::SubmitResult;

// Each limit starts with an empty queue and independent high-water marks.
// The producer waits outside L. No tick can drain the queue between the
// successful submissions, the rejected submission and the first snapshot.
void exerciseLimit(net::EventLoop& owner, const char* name, std::vector<std::string> fill,
                   std::string rejected, SubmitResult reason) {
    constexpr game::QueueLimits limits{.maxCommands = 3, .maxQueuedBytes = 8, .maxPayloadBytes = 6};
    const std::string recovery = "resume";
    const Id rejectedId = fill.size() + 1;
    std::size_t bytes = 0;
    for (const auto& payload : fill) bytes += payload.size();

    std::unique_ptr<game::LogicLoop> logic;
    std::promise<void> started, resume, drained, recovered;
    auto release = resume.get_future();
    std::size_t handled = 0, outputs = 0, ticks = 0;  // L only
    auto checkCommand = [&](const game::GameCommand& command, std::size_t index) {
        owner.assertInLoopThread();
        GW_CHECK(index <= fill.size());
        const bool fresh = index == fill.size();
        GW_CHECK(command.requestId == (fresh ? rejectedId + 1 : index + 1));
        GW_CHECK(command.payload == (fresh ? recovery : fill[index]));
    };
    GW_CHECK(owner.executor().post([&] {
        logic = std::make_unique<game::LogicLoop>(&owner, game::LogicLoopOptions{
            .tickInterval = 1ms, .maxCommandsPerTick = 1, .queueLimits = limits});
        logic->setHandler([&](game::GameCommand command) {
            checkCommand(command, handled++);
            return std::optional{std::move(command)};
        });
        logic->setOutputCallback([&](game::GameCommand command) {
            checkCommand(command, outputs++);
        });
        logic->setMetricCallback([&](const game::LogicTickMetric& tick) {
            owner.assertInLoopThread();
            GW_CHECK(tick.drained <= 1 && tick.produced == tick.drained);
            if (tick.drained == 0) return;
            ++ticks;
            GW_CHECK(handled == ticks && outputs == ticks);
            GW_CHECK(tick.queue.accepted == ticks + tick.queue.depth);
            if (ticks == fill.size()) drained.set_value();
            if (ticks == fill.size() + 1) recovered.set_value();
        });
        logic->start();
        started.set_value();
        GW_CHECK(release.wait_for(10s) == std::future_status::ready);
    }) == net::PostResult::Accepted);
    GW_CHECK(started.get_future().wait_for(5s) == std::future_status::ready);
    GW_CHECK(!owner.isInLoopThread() && logic->running());
    auto submit = [&](Id id, const std::string& payload) {
        game::GameCommand command;
        command.requestId = id;
        command.payload = payload;
        return logic->submit(std::move(command));
    };
    for (std::size_t i = 0; i < fill.size(); ++i) {
        GW_CHECK(submit(i + 1, fill[i]) == SubmitResult::Accepted);
    }
    GW_CHECK(submit(rejectedId, rejected) == reason);
    auto checkRejects = [&](const game::QueueSnapshot& queue) {
        GW_CHECK(queue.rejectedFull == (reason == SubmitResult::QueueFull ? 1U : 0U));
        GW_CHECK(queue.rejectedPayload == (reason == SubmitResult::PayloadTooLarge ? 1U : 0U));
        GW_CHECK(queue.rejectedStopped == 0 && queue.rejectedStale == 0 && queue.droppedStale == 0);
    };
    const auto held = logic->queueSnapshot();
    checkRejects(held);
    GW_CHECK(held.accepting && held.accepted == fill.size());
    GW_CHECK(held.depth == fill.size() && held.queuedBytes == bytes);
    GW_CHECK(held.depthHighWatermark == fill.size() && held.bytesHighWatermark == bytes);
    std::printf("logic limit=%s request=%llu payload=%zu result=%s depth=%zu bytes=%zu\n",
                name, static_cast<unsigned long long>(rejectedId), rejected.size(),
                reason == SubmitResult::QueueFull ? "QueueFull" : "PayloadTooLarge",
                held.depth, held.queuedBytes);

    resume.set_value();
    if (!fill.empty()) GW_CHECK(drained.get_future().wait_for(5s) == std::future_status::ready);
    const auto empty = logic->queueSnapshot();
    GW_CHECK(empty.accepting && empty.depth == 0 && empty.queuedBytes == 0);
    GW_CHECK(submit(rejectedId + 1, recovery) == SubmitResult::Accepted);
    GW_CHECK(recovered.get_future().wait_for(5s) == std::future_status::ready);
    on(owner, [&] {
        const auto dropped = logic->stop();
        GW_CHECK(dropped.droppedCommands == 0 && dropped.droppedBytes == 0);
        const auto final = logic->queueSnapshot();
        checkRejects(final);
        GW_CHECK(!final.accepting && final.depth == 0 && final.queuedBytes == 0);
        GW_CHECK(final.droppedOnStop == 0 && final.droppedBytesOnStop == 0);
        GW_CHECK(final.accepted == fill.size() + 1 && ticks == final.accepted);
        GW_CHECK(final.depthHighWatermark == (fill.empty() ? 1U : fill.size()));
        GW_CHECK(final.bytesHighWatermark == std::max(bytes, recovery.size()));
        GW_CHECK(owner.callbackExceptionCount() == 0);
        logic.reset();
        std::printf("logic limit=%s recovered=%llu handled=%zu outputs=%zu depth=0 bytes=0\n",
                    name, static_cast<unsigned long long>(rejectedId + 1), handled, outputs);
    });
}

}  // namespace

void logicPressure() {
    net::EventLoopThread worker;
    auto& owner = *worker.startLoop();
    exerciseLimit(owner, "count", {"a", "b", "c"}, "x", SubmitResult::QueueFull);
    exerciseLimit(owner, "bytes", {"abcdef", "gh"}, "x", SubmitResult::QueueFull);
    exerciseLimit(owner, "single", {}, "1234567", SubmitResult::PayloadTooLarge);
    worker.stop();
}

}  // namespace gateway
