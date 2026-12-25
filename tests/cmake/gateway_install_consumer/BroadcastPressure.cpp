// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Gateway.h"
#include "Peer.h"

#include <gamenet/core/net/EventLoopThread.h>

#include <array>
#include <span>
#include <utility>

namespace gateway {
namespace {

using Reason = broadcast::BroadcastReason;
using Target = broadcast::BroadcastTarget;
using Targets = std::span<const Target>;

// Only the external coordinator waits. In particular, the management loop
// remains available throughout the pause on the first network owner.
template<class Predicate>
void awaitPressure(const char* stage, Predicate ready) {
    const auto deadline = Clock::now() + 5s;
    while (!ready()) {
        if (Clock::now() >= deadline) {
            std::fprintf(stderr, "broadcast timeout at %s\n", stage);
            std::abort();
        }
        std::this_thread::sleep_for(1ms);
    }
}

void checkProgress(const broadcast::DispatchSummary& result, std::size_t sent,
                   Reason rejected = Reason::None) {
    const auto dropped = rejected == Reason::None ? 0U : 1U;
    GW_CHECK(result.progress && result.scheduledTasks == sent && result.scheduledEndpoints == sent);
    GW_CHECK(result.acceptedEndpoints == sent && result.droppedEndpoints == dropped);
    GW_CHECK(result.reasonCount(rejected) == dropped);
    if (!dropped) {
        awaitPressure("terminal sends", [&] { return result.progress->snapshot().complete; });
    }
    const auto p = result.progress->snapshot();
    GW_CHECK(p.complete && p.scheduledEndpoints == sent && p.acceptedEndpoints == sent);
    GW_CHECK(p.droppedEndpoints == dropped && p.reasonCount(rejected) == dropped);
    GW_CHECK(p.outstandingTasks == 0 && p.outstandingBytes == 0);
}

void exercise(net::EventLoop& management, Targets targets, Peer& first, Peer& second,
              Reason reason, const char* label, char sequence) {
    const bool taskLimit = reason == Reason::OwnerOutstandingTaskLimit;
    const bool byteLimit = reason == Reason::OwnerOutstandingByteLimit;
    const bool globalLimit = reason == Reason::GlobalOutstandingByteLimit;
    const bool queueFull = reason == Reason::DispatchQueueFull;
    const auto owner = targets[0].endpoint()->ownerExecutor();
    const auto other = targets[1].endpoint()->ownerExecutor();
    GW_CHECK(owner.id() != other.id());
    std::printf("GW3-03 case=%c reason=%s held-owner=%llu healthy-owner=%llu\n", sequence, label,
                static_cast<unsigned long long>(owner.id()), static_cast<unsigned long long>(other.id()));

    // Hold 8 bytes on N1. A second 7-byte frame crosses exactly the tested
    // limit. Even the tightest global budget still admits 6 bytes on N2.
    broadcast::DispatchLimits limits{
        .maxOutstandingTasksPerOwner = taskLimit ? 1U : 2U,
        .maxOutstandingBytesPerOwner = byteLimit ? 8U : 15U,
        .maxGlobalOutstandingBytes = globalLimit ? 14U : 15U,
        .lowPriorityOutstandingBytes = 14};
    std::array<std::atomic<unsigned>, 2> scheduled{}, sent{};
    std::atomic<unsigned> drops{};
    broadcast::BroadcastDispatcher dispatcher(limits, [&](const broadcast::BroadcastMetric& metric) {
        const auto id = metric.transportId.value;
        GW_CHECK(id == 1 || id == 2);
        if (metric.event == broadcast::BroadcastMetricEvent::Dropped) {
            GW_CHECK(management.isInLoopThread() && id == 1 && metric.reason == reason);
            GW_CHECK(metric.payloadBytes == 7 && ++drops == 1);
            return;
        }
        GW_CHECK((id == 1 ? owner : other).isInOwnerThread() && metric.reason == Reason::None);
        if (metric.event == broadcast::BroadcastMetricEvent::Scheduled) {
            GW_CHECK(++scheduled[id - 1] == sent[id - 1] + 1);
        } else {
            GW_CHECK(metric.event == broadcast::BroadcastMetricEvent::Sent);
            GW_CHECK(++sent[id - 1] == scheduled[id - 1]);
        }
    });
    auto dispatch = [&](Targets selection, const std::string& payload) {
        return on(management, [&] {
            broadcast::BroadcastRouter router(&management);
            auto plan = router.route(std::make_shared<const std::string>(wire(payload)), selection);
            GW_CHECK(plan.accepted() == selection.size() && plan.dropped() == 0);
            GW_CHECK(plan.batchCount() == selection.size());
            return dispatcher.dispatch(std::move(plan));
        });
    };
    auto checkEmpty = [&](bool accepting) {
        const auto stats = dispatcher.outstandingStats();
        GW_CHECK(stats.global.accepting == accepting && stats.owners.size() == 2);
        GW_CHECK(stats.global.tasks == 0 && stats.global.bytes == 0);
        GW_CHECK(stats.global.peakBytes <= limits.maxGlobalOutstandingBytes);
        GW_CHECK(stats.global.rejectedGlobalByteReservations == (globalLimit ? 1U : 0U));
        for (const auto& local : stats.owners) {
            const bool a = local.ownerId == owner.id();
            GW_CHECK(a || local.ownerId == other.id());
            GW_CHECK(local.tasks == 0 && local.bytes == 0);
            GW_CHECK(local.peakTasks <= limits.maxOutstandingTasksPerOwner);
            GW_CHECK(local.peakBytes <= limits.maxOutstandingBytesPerOwner);
            GW_CHECK(local.rejectedTaskReservations == (a && taskLimit ? 1U : 0U));
            GW_CHECK(local.rejectedByteReservations == (a && byteLimit ? 1U : 0U));
        }
    };

    TestGate gate;
    GW_CHECK(owner.post([&] { gate.pause(); }) == net::PostResult::Accepted);
    awaitPressure("N1 paused", [&] { return gate.entered(); });
    const auto heldPayload = std::string("old") + sequence;
    const auto held = dispatch(targets.first(1), heldPayload);
    GW_CHECK(held.progress && held.scheduledTasks == 1 && held.droppedEndpoints == 0);
    std::atomic<std::size_t> drained{};
    const auto fillers = net::EventLoopOptions{}.maxPendingFunctors - 1;
    if (queueFull) {
        // The first broadcast occupies one ordinary queue slot. Do not use
        // the reserved queue or simulate rejection with a closed endpoint.
        for (std::size_t i = 0; i < fillers; ++i) {
            GW_CHECK(owner.post([&] { ++drained; }) == net::PostResult::Accepted);
        }
        GW_CHECK(owner.post([] {}) == net::PostResult::QueueFull && drained == 0);
    }
    checkProgress(dispatch(targets.first(1), std::string("no") + sequence), 0, reason);
    GW_CHECK(drops == 1 && scheduled[0] == 0);
    // Peaks show how far the rejected reservation got. Current counters
    // must already have returned to the original reservation at every scope.
    const auto rollback = dispatcher.outstandingStats();
    GW_CHECK(rollback.owners.size() == 1 && rollback.global.tasks == 1 && rollback.global.bytes == 8);
    const auto& local = rollback.owners.front();
    GW_CHECK(local.ownerId == owner.id() && local.tasks == 1 && local.bytes == 8);
    GW_CHECK(local.peakTasks == (taskLimit ? 1U : 2U));
    GW_CHECK(local.peakBytes == (taskLimit || byteLimit ? 8U : 15U));
    GW_CHECK(rollback.global.peakBytes == (queueFull ? 15U : 8U));
    GW_CHECK(rollback.global.peakTasks == (queueFull ? 2U : 1U));
    std::printf("rollback reason=%s owner-peaks=%zu/%zu global-peak=%zu tasks=1 bytes=8\n",
                label, local.peakTasks, local.peakBytes, rollback.global.peakBytes);

    const auto healthy = std::string("b") + sequence;
    checkProgress(dispatch(targets.last(1), healthy), 1);
    second.expect(healthy);
    const auto pending = held.progress->snapshot();
    GW_CHECK(!pending.complete && pending.outstandingTasks == 1 && pending.outstandingBytes == 8);
    GW_CHECK(dispatcher.outstanding().bytes == 8 && sent[0] == 0 && sent[1] == 1);
    gate.release();
    checkProgress(held, 1);
    first.expect(heldPayload);
    if (queueFull) {
        awaitPressure("ordinary queue drain", [&] { return drained == fillers; });
        std::printf("DispatchQueueFull fillers=%zu drained=%zu\n", fillers, drained.load());
    }
    checkEmpty(true);
    const auto fresh = std::string("ok") + sequence;
    checkProgress(dispatch(targets, fresh), 2);
    first.expect(fresh);
    second.expect(fresh);
    GW_CHECK(sent[0] == 2 && sent[1] == 2 && drops == 1);
    dispatcher.shutdown();
    checkEmpty(false);
    std::printf("settled reason=%s sent=4 rejected=1 tasks=0 bytes=0\n", label);
}

}  // namespace

void broadcastPressure() {
    net::EventLoopThread thread;
    auto& management = *thread.startLoop();
    std::unique_ptr<net::TcpServer> server;
    std::unique_ptr<session::SessionManager> sessions;
    std::array<std::promise<Target>, 2> ready;
    std::array<std::weak_ptr<net::TcpConnection>, 2> connections;
    std::array<std::weak_ptr<transport::TransportEndpoint>, 2> endpoints;
    std::atomic<std::size_t> connected{}, disconnected{};
    const auto address = on(management, [&] {
        sessions = std::make_unique<session::SessionManager>(&management);
        server = std::make_unique<net::TcpServer>(&management, net::InetAddress(0, true), "budget");
        server->setThreadNum(2);
        server->setAdmissionOptions({.unauthenticatedTimeout = 15s});
        server->setConnectionCallback([&](const net::TcpConnectionPtr& conn) {
            conn->getLoop()->assertInLoopThread();
            GW_CHECK(!management.isInLoopThread());
            if (!conn->connected()) {
                ++disconnected;
                return;
            }
            const auto i = connected++;
            GW_CHECK(i < ready.size());
            auto endpoint = std::make_shared<transport::TcpTransportEndpoint>(
                transport::TransportSessionId{i + 1}, conn);
            GW_CHECK(management.executor().post([&, i, conn, endpoint] {
                auto result = sessions->authenticate(std::to_string(i), endpoint);
                GW_CHECK(result.status == session::AuthenticateStatus::Created && result.session);
                GW_CHECK(server->tryMarkConnectionAuthenticated(conn) == net::PostResult::Accepted);
                connections[i] = conn;
                endpoints[i] = endpoint;
                const auto binding = result.session->binding();
                GW_CHECK(binding.tracked() && binding.isCurrent());
                ready[i].set_value(Target(endpoint, binding));
            }) == net::PostResult::Accepted);
        });
        server->start();
        return server->listenAddress();
    });
    auto target = [&](std::size_t i) {
        auto result = ready[i].get_future();
        GW_CHECK(result.wait_for(5s) == std::future_status::ready);
        return result.get();
    };
    Peer first(address);
    auto a = target(0);
    Peer second(address);
    {
        const std::array targets{std::move(a), target(1)};
        exercise(management, targets, first, second, Reason::OwnerOutstandingTaskLimit,
                 "OwnerOutstandingTaskLimit", '1');
        exercise(management, targets, first, second, Reason::OwnerOutstandingByteLimit,
                 "OwnerOutstandingByteLimit", '2');
        exercise(management, targets, first, second, Reason::GlobalOutstandingByteLimit,
                 "GlobalOutstandingByteLimit", '3');
        exercise(management, targets, first, second, Reason::DispatchQueueFull,
                 "DispatchQueueFull", '4');
    }
    const auto done = on(management, [&] {
        GW_CHECK(sessions->size() == 2 && server->connectionCount() == 2);
        auto stopped = server->stopGracefully({5s});
        sessions->shutdown();
        return stopped;
    });
    first.finish();
    second.finish();
    GW_CHECK(done.wait_for(7s) == std::future_status::ready);
    GW_CHECK(done.get().outcome == net::TcpServerStopOutcome::Drained);
    GW_CHECK(done.get().initialConnectionCount == 2 && done.get().forcedConnectionCount == 0);
    on(management, [&] {
        GW_CHECK(management.callbackExceptionCount() == 0 && connected == 2 && disconnected == 2);
        GW_CHECK(sessions->size() == 0 && server->connectionCount() == 0);
        const auto stats = server->admissionStats();
        GW_CHECK(stats.accepted == 2 && stats.authenticated == 2 && stats.activeConnections == 0);
        GW_CHECK(stats.authenticationTimedOut == 0);
        const auto memory = server->outputMemoryStats();
        GW_CHECK(memory.server.pendingBytes == 0);
        for (const auto& loop : memory.loops) GW_CHECK(loop.pendingBytes == 0);
        for (std::size_t i = 0; i < ready.size(); ++i) {
            GW_CHECK(!sessions->findByPlayer(std::to_string(i)) && !sessions->findByTransport({i + 1}));
            GW_CHECK(connections[i].expired() && endpoints[i].expired());
        }
        sessions.reset();
        server.reset();
    });
    thread.stop();
    std::printf("GW3-03 owners=2 rejected=4 sent=16 Drained remaining=0\n");
}

}  // namespace gateway
