// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Gateway.h"

#include <algorithm>
#include <set>

namespace gateway {

void Gateway::holdLogins() {
    management_.assertInLoopThread();
    GW_CHECK(options_.burst && !waiting_ && clients_.size() == 3 && sessions_.size() == 3);
    waiting_.emplace();
}

void Gateway::checkLogins(bool release) {
    management_.assertInLoopThread();
    GW_CHECK(waiting_ && waiting_->size() == 6 && clients_.size() == 9 && sessions_.size() == 3);
    const auto admission = server_.admissionStats();
    GW_CHECK(admission.activeConnections == 9 && admission.accepted == seen_.bound + 6);
    std::set<std::string> pending{"p0", "p1", "p2", "p3", "excess", "swap"};
    for (Id id : *waiting_) {
        const auto& guest = clients_.at(id);
        GW_CHECK(guest.phase == Phase::Binding && !guest.binding.tracked() && guest.endpoint->isOpen());
        GW_CHECK(guest.pending.empty() && !guest.buffered && pending.erase(guest.player) == 1);
        GW_CHECK(!sessions_.findByTransport({id}) && !sessions_.findByPlayer(guest.player));
    }
    std::printf("cr4 %s active=9 waiting=6 online=3\n", release ? "release-logins" : "pending");
    if (!release) return;
    auto ids = std::move(*waiting_);
    waiting_.reset();
    // Exercise a different binding order even if accept happened to be serial.
    for (auto it = ids.rbegin(); it != ids.rend(); ++it) GW_CHECK(finishBinding(*it));
}

void Gateway::burstBound(const Client& client, const session::SessionBinding& prior) {
    management_.assertInLoopThread();
    const auto& binding = client.binding;
    const auto id = binding.transportId().value;
    const auto current = sessions_.findByTransport({id});
    GW_CHECK(current && current->endpoint() == client.endpoint && current->lastActivity() == now_);
    if (id > 2) {
        GW_CHECK(guestSessions_.size() < 11);
        guestSessions_.push_back(current);
    }
    if (prior.tracked()) {
        GW_CHECK(client.player == "swap" && !prior.isCurrent() && prior.sessionId() == binding.sessionId());
        GW_CHECK(prior.generation() < binding.generation() && !sessions_.findByTransport(prior.transportId()));
        auto& old = clients_.at(prior.transportId().value);
        GW_CHECK(old.phase == Phase::Online && old.binding.generation() == prior.generation());
        old.phase = Phase::Closing;
        ++rebounds_;
        record("superseded", prior, 0, 0);
    }
    std::printf("cr4 login player=%s transport=%llu status=%s\n", client.player.c_str(),
                static_cast<unsigned long long>(id), prior.tracked() ? "Rebound" : "Created");
}

void Gateway::burstClosed(Id id, const Client& client, net::TcpConnectionCloseInfo info) {
    management_.assertInLoopThread();
    using Reason = net::TcpConnectionCloseReason;
    const auto& old = client.binding;
    GW_CHECK(old.tracked() && !client.buffered && client.pending.empty() && !client.timer.valid());
    if (!old.isCurrent()) {
        GW_CHECK(client.phase == Phase::Closing && client.player == "swap" && info.reason == Reason::ForcedShutdown);
        const auto survivor = sessions_.findByPlayer(client.player);
        GW_CHECK(survivor && survivor->sessionId() == old.sessionId() && survivor->binding().generation() > old.generation());
        const auto binding = survivor->binding();
        const auto activity = survivor->lastActivity();
        GW_CHECK(!sessions_.heartbeat({id}, activity + 1s));
        retireBinding(id, old);
        GW_CHECK(binding.isCurrent() && survivor->lastActivity() == activity);
        GW_CHECK(survivor == sessions_.findByPlayer(client.player) && survivor == sessions_.findByTransport(binding.transportId()));
        record("late-offline-ignored", old, 0, 0);
        record("survivor", binding, 0, 0);
        return;
    }
    if (client.phase == Phase::Closing) {
        GW_CHECK(client.player == "excess" && info.reason == Reason::ForcedShutdown);
        record("overload-close", old, 0, 0);
    } else {
        GW_CHECK(client.phase == Phase::Online && info.reason == Reason::PeerEof);
        record("peer-eof", old, 0, 0);
    }
    retireBinding(id, old);
    GW_CHECK(!sessions_.findByPlayer(client.player));
}

void Gateway::checkBurstQueue(bool bytes, unsigned rejects, bool release) {
    management_.assertInLoopThread();
    const auto q = logic_->queueSnapshot();
    GW_CHECK(q.accepting && q.depth == (bytes ? 2U : 4U) && q.queuedBytes == (bytes ? 64U : 32U));
    GW_CHECK(q.depthHighWatermark <= 4 && q.bytesHighWatermark <= 64);
    GW_CHECK(q.rejectedFull == rejects && seen_.queueFull == rejects && rebounds_ == rejects);
    GW_CHECK(!q.rejectedPayload && !q.rejectedStopped && !q.rejectedStale && !q.droppedStale);
    GW_CHECK(!sessions_.findByPlayer("excess") && sessions_.findByPlayer("swap") && sessions_.size() == 8);
    GW_CHECK(reserved_.size() == (release ? 2U : 0U));
    std::printf("cr4 full kind=%s depth=%zu bytes=%zu rejected=%u reserved=%zu\n",
                bytes ? "bytes" : "count", q.depth, q.queuedBytes, rejects, reserved_.size());
    if (release) {
        GW_CHECK(reserved_[0].transportId != reserved_[1].transportId);
        for (auto& command : reserved_) {
            GW_CHECK(command.binding.isCurrent() && command.transportId.value <= 2);
            consume(std::move(command));
        }
        reserved_.clear();
    }
}

bool Gateway::reclaimBurst(std::size_t retired) {
    management_.assertInLoopThread();
    GW_CHECK(!waiting_ && reserved_.empty() && clients_.size() <= 2);
    if (std::any_of(guestSessions_.begin(), guestSessions_.end(), [](const auto& s) { return !s.expired(); })) return false;
    if (retired == 30) return true;  // retain the two final worker witnesses for verifyReleased
    GW_CHECK(clients_.size() == 2 && players_.size() == owners_.size() && guestSessions_.size() == retired - retired_);
    if (retired == retired_) return true;
    GW_CHECK(retired - retired_ == (retired_ ? 11 : 6));
    // The only positional prefix is the two individually fenced residents.
    // onlineSettled has already proved expiration of all temporary endpoints.
    GW_CHECK(players_[0] == "alice" && players_[1] == "bob");
    for (std::size_t i = 2; i < players_.size(); ++i) {
        GW_CHECK(connections_[i].expired() && endpoints_[i].expired() && !sessions_.findByPlayer(players_[i]));
    }
    connections_.resize(2);
    endpoints_.resize(2);
    players_.resize(2);
    owners_.erase(owners_.upper_bound(2), owners_.end());
    guestSessions_.clear();
    retired_ = retired;
    std::printf("cr4 reclaimed retired=%zu residents=2 weak=0 queue=0 bytes=0\n", retired);
    return true;
}

}  // namespace gateway
