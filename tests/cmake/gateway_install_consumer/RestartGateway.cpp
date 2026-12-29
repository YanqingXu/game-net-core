// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Scenario.h"

namespace gateway {

RestartTicket Gateway::ticket() const {
    management_.assertInLoopThread();
    const auto& command = reserved_.at(0);
    GW_CHECK(command.binding.isCurrent());
    return {options_.instance, command.sessionId, command.transportId.value,
            command.binding.generation(), command.requestId, command.payload};
}

net::TcpServerStopFuture Gateway::stopOriginal(RestartTicket& old) {
    management_.assertInLoopThread();
    GW_CHECK(options_.instance == 1 && running_ && seen_.bound == 3 && clients_.size() == 4);
    GW_CHECK(server_.connectionCount() == 4 && sessions_.size() == 3 && sent_ == 3);
    GW_CHECK(reserved_.size() == 2 && seen_.submitted == 2 && seen_.outputs == 2);
    GW_CHECK(timers_.size() == 1 && !timers_.front().expired() && clients_.at(4).timer.valid());
    old = ticket();
    GW_CHECK(old.instance == 1 && old.session == 1 && old.transport == 1 && old.generation == 1 &&
             old.request == 1 && old.payload == "REPLY ECHO alice/1");
    const auto& work = reserved_.back();
    GW_CHECK(work.binding.isCurrent() && work.transportId.value == 3 && work.requestId == 2 &&
             work.payload == "REPLY ECHO work/1");

    running_ = false;
    for (auto& [id, client] : clients_) {
        GW_CHECK(client.phase == (id == 4 ? Phase::Binding : Phase::Online));
        GW_CHECK(client.binding.tracked() == (id != 4));
        clearPending(client);
        retireBinding(id, client.binding);
        GW_CHECK(!sessions_.findByPlayer(client.player));
        client.phase = Phase::Closing;
    }
    GW_CHECK(timers_.front().expired() && seen_.cancelled == 1 && !finishBinding(4) && seen_.stale == 1);
    for (const auto& command : reserved_) {
        GW_CHECK(!command.binding.isCurrent());
        record("management-drop", command.binding, command.requestId, command.payload.size());
        ++seen_.managementDrops;
    }
    reserved_.clear();
    dispatcher_.shutdown();
    sessions_.shutdown();
    GW_CHECK(!sessions_.size());
    std::printf("cr5 revoke replies=2 binding=1 stale=1 timers=0 online=0\n");
    return server_.stopGracefully({5s});
}

// Only value messages cross gateway lifetimes. Resolve authority again on
// the new M before acting on any numeric key, including offline notifications.
bool Gateway::applyRestart(const RestartTicket& message, Action action) {
    management_.assertInLoopThread();
    if (!running_ || message.instance != options_.instance || reserved_.empty()) return false;
    const auto& command = reserved_.front();
    if (message.session != command.sessionId || message.transport != command.transportId.value ||
        message.generation != command.binding.generation() || !command.binding.isCurrent()) return false;
    if (action == Action::Heartbeat) return sessions_.heartbeat(command.transportId, now_);
    if (action == Action::Offline) return sessions_.offline(command.transportId);
    if (message.request != command.requestId || message.payload != command.payload) return false;
    auto result = std::move(reserved_.front());
    reserved_.clear();
    record("cr5 fresh", result.binding, result.requestId, result.payload.size());
    consume(std::move(result));
    return true;
}

void Gateway::replayRestart(const RestartTicket& old) {
    management_.assertInLoopThread();
    GW_CHECK(options_.instance == 2 && reserved_.size() == 1 && clients_.size() == 1);
    const auto fresh = ticket();
    auto collision = old;
    collision.instance = options_.instance;
    GW_CHECK(old.instance == 1 && collision == fresh);
    const auto session = sessions_.findByPlayer("alice");
    GW_CHECK(session && session->lastActivity() == epoch_);
    advance(100ms, 0);
    GW_CHECK(!applyRestart(old, Action::Heartbeat));
    GW_CHECK(!applyRestart(old, Action::Offline));
    GW_CHECK(!applyRestart(old, Action::Reply));
    GW_CHECK(session->lastActivity() == epoch_ && session->binding().isCurrent());
    GW_CHECK(session == sessions_.findByTransport({1}) && session == sessions_.findByPlayer("alice"));
    GW_CHECK(sent_ == 1 && reserved_.size() == 1 && ticket() == fresh);
    std::printf("cr5 stale instance=1 session=1 transport=1 generation=1 request=1 heartbeat=0 offline=0 reply=0\n");
    GW_CHECK(applyRestart(fresh, Action::Reply) && !applyRestart(fresh, Action::Reply));
    GW_CHECK(reserved_.empty());
}

net::TcpServerStopFuture Scenario::drainRestart(RestartTicket* original, std::function<void()> duringDrain) {
    const auto initial = original ? 4U : 0U;
    auto done = on(management_, [&] {
        return original ? gateway_->stopOriginal(*original) : gateway_->stop(0, 2, false);
    });
    const auto repeated = gateway_->observeStop();
    on(logic_, [&] { gateway_->retireLogic(2); });
    if (original) {
        GW_CHECK(done.wait_for(0s) == std::future_status::timeout);
        GW_CHECK(repeated.wait_for(0s) == std::future_status::timeout);
        std::printf("cr5 draining instance=1 repeated=1 ready=0\n");
        duringDrain();
    }
    GW_CHECK(done.wait_for(7s) == std::future_status::ready);
    const auto late = gateway_->observeStop();
    GW_CHECK(repeated.wait_for(0s) == std::future_status::ready && late.wait_for(0s) == std::future_status::ready);
    GW_CHECK(&done.get() == &repeated.get() && &done.get() == &late.get());
    GW_CHECK(done.get().outcome == net::TcpServerStopOutcome::Drained);
    GW_CHECK(done.get().initialConnectionCount == initial && !done.get().forcedConnectionCount);
    on(management_, [&] {
        gateway_->verifyReleased(original ? 4 : 1, 0);
        gateway_.reset();
    });
    logicThread_.stop();
    managementThread_.stop();
    std::printf("cr5 drain instance=%u observers=3 initial=%u forced=0 workerExits=2 joined=2\n",
                original ? 1U : 2U, initial);
    return done;
}

}  // namespace gateway
