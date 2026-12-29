// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "SessionInbox.h"

namespace gateway {

void Gateway::sessionBound(const Client& client, const session::SessionBinding& prior) {
    management_.assertInLoopThread();
    const auto& binding = client.binding;
    const Id id = binding.transportId().value;
    const auto current = sessions_.findByTransport(binding.transportId());
    GW_CHECK(current && current->endpoint() == client.endpoint && current->lastActivity() == now_);
    GW_CHECK(id == seen_.bound + 1 && id <= 5 && client.player == (id == 1 ? "bob" : "alice"));
    if (id == 2) firstSession_ = current;
    if (id == 3 || id == 4) {
        GW_CHECK(firstSession_.lock() == current && prior.tracked() && !prior.isCurrent());
        GW_CHECK(binding.sessionId() == prior.sessionId() && binding.generation() > prior.generation());
        GW_CHECK(prior.transportId().value == id - 1 && !sessions_.findByTransport(prior.transportId()));
        auto& old = clients_.at(id - 1);
        GW_CHECK(old.phase == Phase::Online && old.binding.generation() == prior.generation());
        old.phase = Phase::Closing;
        ++rebounds_;
        record("superseded", prior, 0, 0);
    } else {
        GW_CHECK(!prior.tracked());
        if (id == 5) GW_CHECK(firstSession_.expired() && binding.sessionId() != beforeRefresh_.sessionId());
    }
    constexpr const char* roles[]{"", "bob", "A", "B", "C", "D"};
    std::printf("cr3 login role=%s status=%s transport=%llu\n", roles[id],
                prior.tracked() ? "Rebound" : "Created", static_cast<unsigned long long>(id));
}

void Gateway::releaseOldOutput() {
    management_.assertInLoopThread();
    GW_CHECK(options_.sessions && heldOutput_ && heldOutput_->requestId == 2 && !heldOutput_->binding.isCurrent());
    consume(std::move(*heldOutput_));
    heldOutput_.reset();
}

// The same stream's JOIN has already crossed N -> M. Only now may we
// pause that N, queue the old reply on it and dispatch the old broadcast.
void Gateway::beginRefresh(const Client& client) {
    management_.assertInLoopThread();
    GW_CHECK(client.player == "alice" && client.binding.transportId().value == 4);
    GW_CHECK(!beforeRefresh_.tracked() && heldOutput_ && heldOutput_->requestId == 8);
    beforeRefresh_ = client.binding;
    GW_CHECK(beforeRefresh_.isCurrent() && heldOutput_->binding.generation() == beforeRefresh_.generation());
    record("refresh-pending", beforeRefresh_, 0, 0);
    consume(std::move(*heldOutput_));
    heldOutput_.reset();
}

void Gateway::finishRefresh() {
    management_.assertInLoopThread();
    GW_CHECK(options_.sessions && gate_.entered() && !refreshes_ && beforeRefresh_.isCurrent());
    checkReservation();
    auto& client = clients_.at(4);
    const auto endpoint = client.endpoint;
    const auto transport = beforeRefresh_.transportId();
    const auto prior = sessions_.findByTransport(transport);
    GW_CHECK(prior && prior == firstSession_.lock() && prior->lastActivity() == epoch_);
    const auto result = sessions_.authenticate("alice", endpoint, now_);
    GW_CHECK(result.dispatch == gamenet::DispatchResult::Accepted && result.status == session::AuthenticateStatus::Existing);
    GW_CHECK(result.session == prior && prior->endpoint() == endpoint && endpoint->isOpen());
    client.binding = prior->binding();
    GW_CHECK(client.binding.tracked() && client.binding.isCurrent() && !beforeRefresh_.isCurrent());
    GW_CHECK(client.binding.sessionId() == beforeRefresh_.sessionId() && client.binding.transportId() == transport);
    GW_CHECK(client.binding.generation() > beforeRefresh_.generation());
    ++refreshes_;
    record("refreshed", client.binding, 0, 0);
    std::printf("cr3 login role=R status=Existing transport=4\n");

    // Both operations are keyed only by transport in SessionManager.
    // Validate the captured binding and apply in one M turn, never repost.
    auto deliver = [&](const session::SessionBinding& source, bool heartbeat) {
        const auto current = sessions_.findByTransport(source.transportId());
        if (!source.tracked() || !source.isCurrent() || !current ||
            current->sessionId() != source.sessionId() ||
            current->binding().generation() != source.generation()) return false;
        return heartbeat ? sessions_.heartbeat(source.transportId(), now_ + 1s)
                         : sessions_.offline(source.transportId());
    };
    GW_CHECK(!deliver(beforeRefresh_, true) && !deliver(beforeRefresh_, false));
    GW_CHECK(sessions_.findByTransport(transport) == prior && sessions_.findByPlayer("alice") == prior);
    GW_CHECK(prior->lastActivity() == now_ && client.binding.isCurrent() && sessions_.size() == 2);
    std::printf("cr3 guarded generation=%llu heartbeat=0 offline=0 activity=600\n",
                static_cast<unsigned long long>(beforeRefresh_.generation()));
    checkReservation();
    reply(client, "JOINED alice");
}

bool Gateway::sessionBroadcastSettled() const {
    management_.assertInLoopThread();
    const auto n = progress_.size();
    GW_CHECK(n <= 2);
    if (seen_.offlineTargets != (n ? 1U : 0U)) return false;
    for (const auto& [id, owner] : owners_) {
        const auto expected = id == 1 || id == 4 ? n : 0U;
        const auto accepted = id == 4 && n ? n - 1 : expected;
        if ((scheduled_.contains(id) ? scheduled_.at(id) : 0U) != expected ||
            (delivered_.contains(id) ? delivered_.at(id) : 0U) != accepted) return false;
    }
    return true;
}

namespace {

void step(const char* name) { std::printf("cr3 step=%s\n", name); }

}  // namespace

void clientSessions() {
    Scenario scenario({.tcpClients = true, .sessions = true});
    net::EventLoopThread clientThread;
    auto& loop = *clientThread.startLoop();
    std::unique_ptr<Client> a, b, c, bob;
    std::unique_ptr<SessionInbox> inbox;
    const auto owner = on(loop, [&] {
        inbox = std::make_unique<SessionInbox>(loop);
        auto create = [&](const char* actor) {
            return std::make_unique<Client>(loop, scenario.address, actor, Client::Use::Session);
        };
        a = create("A");
        b = create("B");
        c = create("C");
        bob = create("bob");
        return std::this_thread::get_id();
    });

    auto wait = [&](auto ready) {
        const auto deadline = Clock::now() + 5s;
        while (!on(loop, ready)) {
            GW_CHECK(Clock::now() < deadline);
            std::this_thread::sleep_for(1ms);
        }
    };
    auto paths = [&] { scenario.inspect([&](Gateway& g) { g.checkClientPaths(owner); }); };
    auto sends = [&](unsigned n, unsigned retired) {
        scenario.wait("original sends", [&](const auto& s) {
            return s.unicasts == n && s.disconnected == retired && s.baseConnections == 2;
        });
    };
    auto join = [&](Client& client) {
        on(loop, [&] { client.start(); });
        wait([&] { return client.quiet(1); });
    };
    using Delivery = SessionInbox::Delivery;
    auto echo = [&](Client& client, char role, unsigned seq, unsigned frame, Delivery how) {
        on(loop, [&] { inbox->submit(client, role, seq, how); });
        wait([&] { return client.quiet(frame) && inbox->ready(role, seq, how); });
    };
    auto ping = [&](unsigned seq) {
        on(loop, [&] { bob->expect("REPLY PING bob/" + std::to_string(seq)); bob->send("PING bob/" + std::to_string(seq)); });
        wait([&] { return bob->quiet(3 + seq); });
    };

    step("bob");
    join(*bob);
    scenario.onlineBaseline(1, 0);
    step("A");
    join(*a);
    scenario.onlineBaseline(2, 0);
    paths();

    step("A1");
    echo(*a, 'A', 1, 2, Delivery::Late);
    sends(3, 0);
    step("A2");
    on(loop, [&] { inbox->submit(*a, 'A', 2, Delivery::UpstreamDrop); });
    scenario.wait("held M output", [](const auto& s) { return s.outputs == 2; });
    wait([&] { return a->quiet(2); });
    on(loop, [&] { a->supersede(); inbox->revoke('A', 2); });

    step("B");
    join(*b);
    wait([&] { return a->released(); });
    sends(4, 1);
    paths();
    step("B1");
    echo(*b, 'B', 1, 2, Delivery::Late);
    sends(5, 1);
    step("B2");
    auto gate = scenario.armHandler();
    on(loop, [&] { inbox->submit(*b, 'B', 2, Delivery::UpstreamDrop); });
    scenario.wait("handler entered", [&](const auto& s) {
        return gate->entered() && s.submitted == 4 && s.outputs == 3;
    });
    step("B3");
    on(loop, [&] { inbox->submit(*b, 'B', 3, Delivery::UpstreamDrop); });
    scenario.wait("queued behind handler", [](const auto& s) {
        return s.submitted == 5 && s.queueDepth == 1 && s.queueBytes == std::string_view("ECHO B/3").size();
    });
    wait([&] { return b->quiet(2); });
    on(loop, [&] { b->supersede(); inbox->revoke('B', 3); });

    step("C");
    join(*c);
    wait([&] { return b->released(); });
    sends(6, 2);
    paths();
    step("release");
    gate->release();
    scenario.wait("two stale commands", [](const auto& s) {
        return !s.queueDepth && !s.queueBytes && s.logicDrops == 2 && s.outputs == 3;
    });
    std::printf("cr3 logic skipped=5 revoked=4 dropped=2\n");
    scenario.inspect([](Gateway& g) { g.releaseOldOutput(); });

    step("C1");
    echo(*c, 'C', 1, 2, Delivery::Current);
    sends(7, 2);
    scenario.replayOffline();
    on(loop, [&] { inbox->replay('B'); inbox->replay('A'); inbox->settle('C'); });
    scenario.onlineBaseline(2, 2);

    step("C2");
    echo(*c, 'C', 2, 3, Delivery::Late);
    sends(8, 2);
    step("C3");
    on(loop, [&] { inbox->submit(*c, 'C', 3, Delivery::LateTimeoutOnly); });
    scenario.wait("retained before refresh", [](const auto& s) { return s.outputs == 6; });
    wait([&] { return c->quiet(3) && inbox->ready('C', 3, Delivery::LateTimeoutOnly); });
    step("renew");
    on(loop, [&] { c->expect("JOINED alice"); c->send("JOIN alice"); });
    scenario.wait("old send queued on paused owner", [](const auto& s) { return s.gateEntered; });
    step("cast-old");
    on(loop, [&] { bob->expect("CAST old"); bob->send("CAST old"); });
    wait([&] { return bob->quiet(2); });
    scenario.wait("one reserved target", [](const auto& s) { return s.outputs == 7 && s.readyToReplace; });
    scenario.advance(600ms);
    on(loop, [&] { inbox->revoke('C', 2); });

    step("refresh");
    scenario.inspect([](Gateway& g) { g.finishRefresh(); });
    scenario.resume(Stage::Owner);
    wait([&] { return c->quiet(4); });
    scenario.wait("original N cancellations", [](const auto& s) {
        return s.ownerDrops == 1 && s.offlineTargets == 1 && s.completedBroadcasts == 1 && !s.outstandingTasks;
    });
    scenario.onlineBaseline(2, 2);
    paths();

    step("cast-new");
    on(loop, [&] { c->expect("CAST new"); bob->expect("CAST new"); bob->send("CAST new"); });
    wait([&] { return c->quiet(5) && bob->quiet(3); });
    scenario.onlineBaseline(2, 2);
    scenario.advance(1001ms);  // No post-refresh alice command has extended the deadline.
    step("R2");
    echo(*c, 'R', 2, 6, Delivery::Current);
    sends(10, 2);
    on(loop, [&] { inbox->replay('C'); inbox->settle('R'); });
    step("ping1");
    ping(1);
    scenario.onlineBaseline(2, 2);

    step("R3");
    echo(*c, 'R', 3, 7, Delivery::Late);
    sends(12, 2);
    step("offline");
    on(loop, [&] { c->disconnect(7, 7); });
    wait([&] { return c->released(); });
    on(loop, [&] { inbox->revoke('R', 1); });
    scenario.onlineBaseline(1, 3);
    step("D");
    join(*c);
    scenario.onlineBaseline(2, 3);
    paths();
    step("D3");
    echo(*c, 'D', 3, 2, Delivery::Current);
    sends(14, 3);
    on(loop, [&] {
        inbox->replay('R');
        inbox->replay('C', true);  // Same client, login number and sequence. Only the TCP epoch changed.
        inbox->settle('D');
        inbox->check();
    });
    step("ping2");
    ping(2);
    scenario.onlineBaseline(2, 3);

    step("stop");
    on(loop, [&] { c->disconnect(2, 2); bob->disconnect(5, 5); });
    wait([&] { return c->released() && bob->released(); });
    on(loop, [&] {
        GW_CHECK(a->released() && b->released());
        a.reset();
        b.reset();
        c.reset();
        bob.reset();
        inbox.reset();
        GW_CHECK(!loop.attachedLifecycleNodeCount() && !loop.pendingLifecycleNodeCount());
        GW_CHECK(!loop.callbackExceptionCount() && !loop.pendingFunctorCount());
        std::printf("cr3 released nodes=0 weak=0 timers=0 bytes=0 exceptions=0\n");
    });
    clientThread.stop();
    std::printf("cr3 client-exit\n");
    scenario.onlineBaseline(0, 5);
    scenario.drain({}, 5, 15, 2);
}

}  // namespace gateway
