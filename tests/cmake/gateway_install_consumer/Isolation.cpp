// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Gateway.h"

namespace gateway {

std::shared_ptr<QueueGates> Gateway::armQueue() {
    logicOwner_.assertInLoopThread();
    GW_CHECK(options_.isolation() && !queueGates_ && logic_->queueSnapshot().depth == 0);
    queueGates_ = std::make_shared<QueueGates>();
    return queueGates_;
}

void Gateway::checkFull(std::size_t depth, std::size_t bytes, std::size_t rejects) const {
    management_.assertInLoopThread();
    const auto q = logic_->queueSnapshot();
    GW_CHECK(q.accepting && q.depth == depth && q.queuedBytes == bytes);
    GW_CHECK((depth == 4 && bytes == 32) || (depth == 2 && bytes == 64));
    GW_CHECK(q.depthHighWatermark <= 4 && q.bytesHighWatermark <= 64);
    GW_CHECK(seen_.queueFull == rejects && q.rejectedFull == rejects);
    GW_CHECK(!q.rejectedPayload && !q.rejectedStopped && !q.rejectedStale && !q.droppedStale);
    GW_CHECK(!sessions_.findByPlayer("excess") && sessions_.findByPlayer("producer"));
    std::printf("ol3 full=%s depth=%zu bytes=%zu rejected=%zu\n",
                depth == 4 ? "count" : "bytes", q.depth, q.queuedBytes, q.rejectedFull);
}

std::shared_ptr<TestGate> Gateway::pauseFirstOwner() {
    management_.assertInLoopThread();
    GW_CHECK(!seed_ && progress_.empty() && dispatcher_.outstanding().tasks == 0);
    auto gate = std::make_shared<TestGate>();
    const auto owner = clients_.at(1).endpoint->ownerExecutor();
    GW_CHECK(owner.id() != clients_.at(2).endpoint->ownerExecutor().id());
    GW_CHECK(!heldOwner_ || heldOwner_ == owner.id());
    heldOwner_ = owner.id();
    GW_CHECK(owner.post([gate, owner] {
        GW_CHECK(owner.isInOwnerThread());
        gate->pause();
    }) == net::PostResult::Accepted);
    return gate;
}

void Gateway::reserveFirstOwner() {
    management_.assertInLoopThread();
    const auto& a = clients_.at(1);
    const std::array target{broadcast::BroadcastTarget(a.endpoint, a.binding)};
    auto bytes = encoder_.encode("reserve-hold");
    GW_CHECK(bytes && bytes->size() == 16 && !seed_);
    auto plan = router_.route(std::make_shared<const std::string>(std::move(*bytes)), target);
    auto result = dispatcher_.dispatch(std::move(plan));
    GW_CHECK(result.progress && result.scheduledTasks == 1 && result.droppedEndpoints == 0);
    seed_ = std::move(result.progress);
    const auto seed = seed_->snapshot();
    GW_CHECK(!seed.complete && seed.outstandingTasks == 1 && seed.outstandingBytes == 16);
    std::printf("ol3 seed=1 owner=%llu tasks=1 bytes=16 limit=24\n",
                static_cast<unsigned long long>(heldOwner_));
}

// Bob's partial delivery does not release the seed on Alice's owner.
// Snapshot the rollback after metrics have arrived and before gate release.
bool Gateway::checkPartial(bool released) {
    management_.assertInLoopThread();
    GW_CHECK(seed_ && progress_.size() == 1);
    const auto seq = seen_.completedBroadcasts + 1;
    const auto seed = seed_->snapshot();
    const auto partial = progress_.front()->snapshot();
    if (!partial.complete || seed.complete != released || delivered_[2] != seq ||
        delivered_[1] != seq - !released || byteRejects_ != highWater_) return false;
    GW_CHECK(scheduled_ == delivered_ && scheduled_.size() == 2);
    GW_CHECK(partial.scheduledEndpoints == 1 && partial.acceptedEndpoints == 1 && partial.droppedEndpoints == 1);
    GW_CHECK(partial.reasonCount(broadcast::BroadcastReason::OwnerOutstandingByteLimit) == 1);
    GW_CHECK(!partial.outstandingTasks && !partial.outstandingBytes);
    GW_CHECK(seed.scheduledEndpoints == 1 && seed.acceptedEndpoints == released && !seed.droppedEndpoints);
    GW_CHECK(seed.outstandingTasks == !released && seed.outstandingBytes == (released ? 0U : 16U));
    const auto stats = dispatcher_.outstandingStats();
    GW_CHECK(stats.owners.size() == 2 && stats.global.accepting && !stats.global.rejectedGlobalByteReservations);
    GW_CHECK(stats.global.tasks == seed.outstandingTasks && stats.global.bytes == seed.outstandingBytes);
    GW_CHECK(stats.global.peakBytes <= 48 && stats.global.peakTasks <= 4);
    for (const auto& scope : stats.owners) {
        const bool first = scope.ownerId == heldOwner_;
        GW_CHECK(first || scope.ownerId == clients_.at(2).endpoint->ownerExecutor().id());
        GW_CHECK(scope.tasks == (first ? seed.outstandingTasks : 0));
        GW_CHECK(scope.bytes == (first ? seed.outstandingBytes : 0));
        GW_CHECK(scope.peakTasks == (first ? 2U : 1U) && scope.peakBytes <= 24);
        GW_CHECK(!scope.rejectedTaskReservations && scope.rejectedByteReservations == (first ? byteRejects_ : 0));
    }
    std::printf("ol3 rollback=%zu held=%d tasks=%zu bytes=%zu rejected=1 sent=1\n",
                byteRejects_, !released, stats.global.tasks, stats.global.bytes);
    if (released) {
        // Only the two-target command participates in the logic ledger.
        // The separate seed and the partial send each contributed one receipt.
        ++seen_.completedBroadcasts;
        seed_.reset();
        progress_.clear();
    }
    return true;
}

void Gateway::beginExpiry() {
    management_.assertInLoopThread();
    GW_CHECK(!expiring_ && sessions_.size() == 10 && clients_.size() == 10);
    GW_CHECK(sessions_.expireIdle(Clock::now()) == 0);
    expiring_ = 8;
    std::printf("ol3 cohort=8 batch=2 timeout_ms=5000\n");
}

void Gateway::expirePair(std::size_t remaining) {
    management_.assertInLoopThread();
    GW_CHECK(expiring_ == remaining + 2);
    const auto now = Clock::now();
    std::map<Id, Clock::duration> eligible;
    for (const auto& [id, client] : clients_) {
        if (id <= 2 || !client.binding.isCurrent()) continue;
        const auto current = sessions_.findByTransport({id});
        GW_CHECK(current && client.player.starts_with("idle") && now - current->lastActivity() >= 5s);
        eligible.emplace(id, now - current->lastActivity());
    }
    GW_CHECK(eligible.size() == expiring_);
    const auto batch = sessions_.expireIdleBatch(now);
    GW_CHECK(batch.expired == 2 && batch.readyRemaining == (remaining != 0));
    GW_CHECK(sessions_.size() == remaining + 2);
    std::size_t revoked = 0;
    for (const auto& [id, age] : eligible) {
        const auto& client = clients_.at(id);
        if (client.binding.isCurrent()) continue;
        GW_CHECK(!sessions_.findByTransport({id}) && !sessions_.findByPlayer(client.player));
        ++revoked;
        record("expired", client.binding, 0, 0);
        std::printf("ol3 idle=%llu age_ms=%lld\n", static_cast<unsigned long long>(id),
                    static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(age).count()));
    }
    GW_CHECK(revoked == 2 && clients_.at(1).binding.isCurrent() && clients_.at(2).binding.isCurrent());
    expiring_ = remaining;
    if (!expiring_) GW_CHECK(sessions_.expireIdle(now) == 0);
    std::printf("ol3 expired=2 remaining=%zu ready=%d\n", remaining, batch.readyRemaining);
}

void Gateway::checkPressureClose(Id id, const Client& client, net::TcpConnectionCloseInfo info) {
    management_.assertInLoopThread();
    using Reason = net::TcpConnectionCloseReason;
    GW_CHECK(client.buffered == 0 && !client.timer.valid() && client.binding.tracked());
    if (client.phase == Phase::Closing) {
        GW_CHECK(client.player == "excess" && info.reason == Reason::ForcedShutdown && client.binding.isCurrent());
        record("overload-close", client.binding, 0, 0);
    } else if (!client.binding.isCurrent()) {
        GW_CHECK(client.player.starts_with("idle") && info.reason == Reason::ForcedShutdown);
        record("idle-close", client.binding, 0, 0);
    } else {
        GW_CHECK(info.reason == Reason::PeerEof);
        record("peer-eof", client.binding, 0, 0);
    }
    retireBinding(id, client.binding);
    GW_CHECK(!sessions_.findByPlayer(client.player));
}

bool Gateway::prunePressure(std::size_t retired) {
    management_.assertInLoopThread();
    GW_CHECK(!expiring_ && !seed_ && timers_.empty() && !seen_.stale);
    GW_CHECK(guestSessions_.size() == retired - retired_ && players_.size() == owners_.size());
    const auto queue = logic_->queueSnapshot();
    GW_CHECK(queue.rejectedFull == seen_.queueFull && queue.accepted == seen_.submitted);
    GW_CHECK(queue.depthHighWatermark <= 4 && queue.bytesHighWatermark <= 64);
    if (retired == retired_) return true;
    for (const auto& witness : guestSessions_) {
        if (!witness.expired()) return false;
    }
    for (std::size_t i = 2; i < players_.size(); ++i) {
        const auto id = retired_ + i + 1;
        GW_CHECK(!clients_.contains(id) && !sessions_.findByTransport({id}));
        GW_CHECK(!sessions_.findByPlayer(players_[i]) && connections_[i].expired() && endpoints_[i].expired());
        GW_CHECK(!scheduled_.contains(id) && !delivered_.contains(id) && owners_.erase(id) == 1);
    }
    guestSessions_.clear();
    connections_.resize(2);
    endpoints_.resize(2);
    players_.resize(2);
    retired_ = retired;
    std::printf("ol3 reclaimed=%zu witnesses=0 guestIndexes=0\n", retired_);
    return true;
}

}  // namespace gateway
