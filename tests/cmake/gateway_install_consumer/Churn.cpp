// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Gateway.h"

namespace gateway {

std::shared_ptr<TestGate> Gateway::armHandler() {
    logicOwner_.assertInLoopThread();
    GW_CHECK((options_.churn || options_.sessions) && !handlerGate_);
    handlerGate_ = std::make_shared<TestGate>();
    return handlerGate_;
}

void Gateway::guestBound(const Client& client, const session::SessionBinding& prior) {
    management_.assertInLoopThread();
    const auto& binding = client.binding;
    const auto id = binding.transportId().value;
    const auto first = retired_ + 3;
    GW_CHECK(client.player == "guest" && id >= first && id < first + 4);
    GW_CHECK(sessions_.size() == 3);
    auto current = sessions_.findByPlayer(client.player);
    GW_CHECK(current && current->endpoint() == client.endpoint);
    if (id == first || id == first + 3) {
        GW_CHECK(!prior.tracked() && guestSessions_.size() == (id == first ? 0U : 1U));
        if (id != first) GW_CHECK(guestSessions_.front().expired());
        guestSessions_.push_back(current);
        return;
    }
    GW_CHECK(prior.tracked() && !prior.isCurrent() && prior.transportId().value == id - 1);
    GW_CHECK(prior.sessionId() == binding.sessionId() && prior.generation() < binding.generation());
    GW_CHECK(!sessions_.findByTransport(prior.transportId()));
    GW_CHECK(guestSessions_.size() == 1 && guestSessions_.front().lock() == current);
    auto& old = clients_.at(id - 1);
    GW_CHECK(old.phase == Phase::Online && old.binding.generation() == prior.generation());
    old.phase = Phase::Closing;
    record("superseded", prior, 0, 0);
    record("rebound", binding, 0, 0);
    ++rebounds_;
}

void Gateway::guestClosed(Id id, const Client& client, net::TcpConnectionCloseInfo info) {
    management_.assertInLoopThread();
    const auto first = retired_ + 3;
    const auto& binding = client.binding;
    GW_CHECK(client.player == "guest" && id >= first && id < first + 4);
    GW_CHECK(binding.tracked() && binding.transportId().value == id);
    GW_CHECK(client.buffered == 0 && !client.timer.valid());
    using Reason = net::TcpConnectionCloseReason;
    if (id < first + 2) {
        GW_CHECK(info.reason == Reason::ForcedShutdown && client.phase == Phase::Closing);
        GW_CHECK(!binding.isCurrent() && !sessions_.findByTransport({id}));
        GW_CHECK(late_.size() < 2 && late_.emplace(id, binding).second);
        record("deferred-offline", binding, 0, 0);
        return;
    }
    if (id == first + 3) {
        std::printf("ol abort transport=%llu native=%d\n", static_cast<unsigned long long>(id), info.nativeError);
        GW_CHECK(info.reason == Reason::Reset && info.nativeError != 0 && binding.isCurrent());
        ++resetGuests_;
        record("reset", binding, 0, 0);
    } else if (retired_ / 4 % 25 == 0) {
        GW_CHECK(info.reason == Reason::ForcedShutdown && !binding.isCurrent());
        record("idle-close", binding, 0, 0);
    } else {
        GW_CHECK(info.reason == Reason::PeerEof && binding.isCurrent());
        record("peer-eof", binding, 0, 0);
    }
    retireBinding(id, binding);
    GW_CHECK(!sessions_.findByPlayer(client.player) && sessions_.size() == 2);
}

// Network callbacks may arrive in either order. Only the application
// notifications are delayed. They own neither a socket nor a session view.
void Gateway::replayOffline() {
    management_.assertInLoopThread();
    const Id c = options_.sessions ? 4 : retired_ + 5;
    const auto& guest = clients_.at(c);
    GW_CHECK(late_.size() == 2 && guest.phase == Phase::Online);
    const auto survivor = sessions_.findByTransport({c});
    GW_CHECK(survivor && guest.binding.tracked() && guest.binding.isCurrent());
    const auto activity = survivor->lastActivity();
    for (Id id : {c - 1, c - 2}) {
        const auto& old = late_.at(id);
        GW_CHECK(!clients_.contains(id) && !old.isCurrent());
        GW_CHECK(old.transportId().value == id && old.sessionId() == guest.binding.sessionId());
        GW_CHECK(old.generation() < guest.binding.generation());
        GW_CHECK(!sessions_.heartbeat({id}, activity + 1s));
        retireBinding(id, old);
        const auto current = sessions_.findByTransport({c});
        GW_CHECK(current == survivor && current->lastActivity() == activity);
        GW_CHECK(current && current == sessions_.findByPlayer(options_.sessions ? "alice" : "guest"));
        GW_CHECK(sessions_.size() == (options_.sessions ? 2U : 3U));
        GW_CHECK(guest.binding.isCurrent() && current->binding().generation() == guest.binding.generation());
        GW_CHECK(current->endpoint() == guest.endpoint);
        record("late-offline-ignored", old, 0, 0);
        record("survivor", guest.binding, 0, 0);
        late_.erase(id);
        ++seen_.lateDisconnects;
    }
}

void Gateway::sweepGuest() {
    management_.assertInLoopThread();
    const Id c = retired_ + 5;
    const auto guest = sessions_.findByTransport({c});
    const auto age = guest ? now_ - guest->lastActivity() : Clock::duration::zero();
    const auto count = sessions_.expireIdle(now_);
    if (!count) return;
    GW_CHECK(count == 1 && retired_ / 4 % 25 == 0 && guest && age >= 5s);
    GW_CHECK(!sessions_.findByTransport({c}) && !sessions_.findByPlayer("guest") && sessions_.size() == 2);
    GW_CHECK(sessions_.expireIdle(now_) == 0);
    const auto& binding = clients_.at(c).binding;
    GW_CHECK(!binding.isCurrent());
    ++expiredGuests_;
    record("expired", binding, 0, 0);
    std::printf("ol idle transport=%llu age_ms=%lld\n", static_cast<unsigned long long>(c),
                static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(age).count()));
}

bool Gateway::pruneGuests(std::size_t retired) {
    management_.assertInLoopThread();
    if (retired == retired_) return true;  // A broadcast metric may still be en route.
    GW_CHECK(retired == retired_ + 4 && late_.empty() && owners_.size() == 6);
    GW_CHECK(players_.size() == 6 && timers_.size() == 2 && guestSessions_.size() == 2);
    GW_CHECK(rebounds_ == retired / 2 && seen_.lateDisconnects == rebounds_);
    GW_CHECK(resetGuests_ == retired / 4 && expiredGuests_ == (resetGuests_ + 24) / 25);
    GW_CHECK(!sessions_.findByPlayer("guest") && seen_.stale == 0);
    for (const auto& witness : guestSessions_) {
        if (!witness.expired()) return false;
    }
    for (Id id = retired_ + 3; id <= retired + 2; ++id) {
        GW_CHECK(!clients_.contains(id) && !sessions_.findByTransport({id}));
        GW_CHECK(!scheduled_.contains(id) && !delivered_.contains(id));
        GW_CHECK(connections_[id - retired_ - 1].expired() && endpoints_[id - retired_ - 1].expired());
        GW_CHECK(owners_.erase(id) == 1);
    }
    connections_.resize(2);
    endpoints_.resize(2);
    players_.resize(2);
    timers_.clear();
    guestSessions_.clear();
    retired_ = retired;
    std::printf("ol reclaimed=%zu timers=%zu deferred=0 guestIndexes=0 witnesses=0\n", retired_, seen_.cancelled);
    return true;
}

}  // namespace gateway
