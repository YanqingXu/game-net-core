// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Client.h"
#include "Relay.h"

namespace gateway {
namespace {

template<class F>
void awaitClient(net::EventLoop& loop, F ready) {
    const auto deadline = Clock::now() + 5s;
    while (!on(loop, ready)) {
        GW_CHECK(Clock::now() < deadline);
        std::this_thread::sleep_for(1ms);
    }
}

void sendRequest(Client& client, const std::string& payload) {
    client.expect("REPLY " + payload);
    client.send(payload);
}

void checkedExit(net::EventLoop& loop, const char* name) {
    loop.assertInLoopThread();
    GW_CHECK(!loop.attachedLifecycleNodeCount() && !loop.pendingLifecycleNodeCount());
    GW_CHECK(!loop.callbackExceptionCount() && !loop.pendingFunctorCount());
    std::printf("cr4 released loop=%s nodes=0 weak=0 timers=0 bytes=0 exceptions=0\n", name);
}

// All clients remain allocated between cycles. A single C task admits
// a cohort. No wait for another client is permitted inside this task.
struct Group {
    using Ptr = std::unique_ptr<Client>;
    Ptr alice, bob, excess, a, b, c;
    std::array<Ptr, 4> producers;
    unsigned residentFrame{1};

    Group(net::EventLoop& owner, const net::InetAddress& address) {
        auto make = [&](const std::string& name) {
            return std::make_unique<Client>(owner, address, name, Client::Use::Burst);
        };
        alice = make("alice");
        bob = make("bob");
        excess = make("excess");
        a = make("swapA");
        b = make("swapB");
        c = make("swapC");
        for (unsigned i = 0; i < producers.size(); ++i) producers[i] = make("p" + std::to_string(i));
    }

    void grant(unsigned wave) {
        std::printf("cr4 grant wave=%u members=6 retry=0\n", wave);
        for (auto& p : producers) p->start();
        excess->start();
        a->start();
        std::printf("cr4 submitted wave=%u members=6\n", wave);
    }

    bool joined() const {
        for (const auto& p : producers) if (!p->quiet(1)) return false;
        return excess->quiet(1) && a->quiet(1);
    }

    void ping(const std::string& tag) {
        for (auto* p : {alice.get(), bob.get()}) p->exchange("PING " + tag);
        ++residentFrame;
    }

    bool received() const { return alice->quiet(residentFrame) && bob->quiet(residentFrame); }

    void closeGuests(bool seed) {
        for (unsigned i = 0; i < producers.size(); ++i) producers[i]->disconnect(seed ? 1 : i < 2 ? 3 : 2);
        excess->disconnect(seed ? 1 : 2);
        if (seed) a->disconnect(1);
        else c->disconnect(2);
    }

    bool retired(bool seed) const {
        for (const auto& p : producers) if (!p->released()) return false;
        return excess->released() && a->released() && (seed || (b->released() && c->released()));
    }
};

}  // namespace

void clientBurst() {
    Scenario scenario({.tcpClients = true, .burst = true});
    net::EventLoopThread clients, reader;
    auto& loop = *clients.startLoop();
    auto& slowLoop = *reader.startLoop();
    std::unique_ptr<Group> group;
    std::unique_ptr<Client> slow;
    Relay relay;
    auto owner = on(loop, [&] {
        group = std::make_unique<Group>(loop, scenario.address);
        return std::this_thread::get_id();
    });
    on(slowLoop, [&] {
        GW_CHECK(std::this_thread::get_id() != owner);
        slow = std::make_unique<Client>(slowLoop, relay.address(), "slow", Client::Use::Burst);
    });
    auto paths = [&] { scenario.inspect([&](Gateway& g) { g.checkClientPaths(owner); }); };
    auto join = [&](Client& client) {
        on(loop, [&] { client.start(); });
        awaitClient(loop, [&] { return client.quiet(1); });
    };
    // A network receipt can precede its send observation. Fence both ends
    // without requiring an empty output budget while the slow frame is live.
    auto settled = [&](unsigned live) {
        scenario.wait("all sends observed", [&](const auto& s) {
            return s.connections == live && s.online == live && s.baseConnections == live &&
                   s.unicasts == s.bound + s.outputs && s.outputs == s.submitted &&
                   !s.queueDepth && !s.queueBytes && !s.reserved;
        });
    };
    auto ping = [&](const std::string& tag) {
        on(loop, [&] { group->ping(tag); });
        awaitClient(loop, [&] { return group->received(); });
    };

    std::printf("cr4 step=residents\n");
    join(*group->alice);
    join(*group->bob);
    scenario.onlineBaseline(2, 0);
    paths();
    std::printf("cr4 step=seed\n");
    on(loop, [&] { group->grant(0); });
    awaitClient(loop, [&] { return group->joined(); });
    settled(8);
    on(loop, [&] { group->closeGuests(true); });
    awaitClient(loop, [&] { return group->retired(true); });
    scenario.onlineBaseline(2, 6);
    paths();

    for (unsigned wave = 1; wave <= 2; ++wave) {
        auto step = [wave](const char* name) { std::printf("cr4 step=%u.%s\n", wave, name); };
        step("slow");
        scenario.advance(wave * 100ms);
        on(slowLoop, [&] { slow->start(); });
        relay.connect(scenario.address, 16 * 1024);
        relay.slowRequest(wave, "JOIN slow");
        relay.slowReply(wave, 1, "JOINED slow");
        awaitClient(slowLoop, [&] { return slow->quiet(1); });
        on(slowLoop, [&] {
            slow->expectBulk();
            slow->send("bulk");
        });
        relay.slowRequest(wave, "bulk");
        scenario.wait("slow reader high water", [&](const auto& s) {
            return s.highWater == wave && s.unicasts == s.bound + s.outputs;
        });
        scenario.checkSlowReader(true);

        step("batch");
        scenario.inspect([](Gateway& g) { g.holdLogins(); });
        on(loop, [&] { group->grant(wave); });
        scenario.wait("pending cohort", [](const auto& s) { return s.waiting == 6; });
        scenario.inspect([](Gateway& g) { g.checkLogins(false); });
        ping("batch");
        scenario.inspect([](Gateway& g) { g.checkLogins(true); });
        awaitClient(loop, [&] { return group->joined(); });
        settled(9);
        scenario.checkSlowReader(true);

        for (bool bytes : {false, true}) {
            const unsigned n = bytes ? 2 : 4;
            const unsigned rejects = 2 * wave - !bytes;
            step(bytes ? "bytes" : "count");
            on(loop, [&] { group->ping(bytes ? "full/b" : "full/c"); });
            scenario.wait("two committed resident outputs", [](const auto& s) { return s.reserved == 2; });
            auto pause = scenario.pauseLogic();
            on(loop, [&] {
                for (unsigned i = 0; i < n; ++i) {
                    std::string payload = "ECHO p" + std::to_string(i) + (bytes ? "b" : "c");
                    if (bytes) payload.resize(32, 'x');
                    sendRequest(*group->producers[i], payload);
                }
            });
            scenario.wait("occupied logic queue", [&](const auto& s) {
                return s.queueDepth == n && s.queueBytes == (bytes ? 64U : 32U);
            });
            on(loop, [&] { group->excess->overload(bytes ? 2 : 1); });
            awaitClient(loop, [&] { return group->excess->released(); });
            auto eight = [&] {
                scenario.wait("temporary connection retired", [&](const auto& s) {
                    return s.queueFull == rejects && s.connections == 8 && s.online == 8 && s.baseConnections == 8;
                });
            };
            eight();
            auto& old = bytes ? group->b : group->a;
            auto& next = bytes ? group->c : group->b;
            on(loop, [&] { old->supersede(); next->start(); });
            awaitClient(loop, [&] { return old->released() && next->quiet(1); });
            eight();
            scenario.inspect([&](Gateway& g) { g.checkBurstQueue(bytes, rejects, true); });
            awaitClient(loop, [&] { return group->received(); });
            scenario.inspect([&](Gateway& g) { g.checkBurstQueue(bytes, rejects, false); });
            scenario.checkSlowReader(true);
            std::printf("cr4 resume-logic rejected=%u\n", rejects);
            pause->release();
            awaitClient(loop, [&] {
                for (unsigned i = 0; i < n; ++i) if (!group->producers[i]->quiet(bytes ? 3 : 2)) return false;
                return true;
            });
            settled(8);
            join(*group->excess);
            on(loop, [&] { sendRequest(*group->excess, "deny"); });
            awaitClient(loop, [&] { return group->excess->quiet(2); });
            settled(9);
        }

        step("reuse");
        on(loop, [&] { group->c->exchange("ECHO"); });
        awaitClient(loop, [&] { return group->c->quiet(2); });
        ping("reuse");
        settled(9);
        scenario.checkSlowReader(true);
        std::printf("cr4 resume-slow wave=%u\n", wave);
#ifdef GATEWAY_RSS_PROBE
        recovery_storage::inspectRss(wave == 1 ? "wave1" : "wave2");
#endif
        relay.slowBulk(wave);
        awaitClient(slowLoop, [&] { return slow->quiet(2); });
        scenario.wait("slow frame drained", [](const auto& s) { return !s.pendingScopes; });
        scenario.checkSlowReader(false);
#ifdef GATEWAY_RSS_PROBE
        recovery_storage::inspectRss(wave == 1 ? "drained1" : "drained2");
#endif
        on(slowLoop, [&] { slow->exchange("PING"); });
        const auto resume = "PING slow/" + std::to_string(wave) + "/2";
        relay.slowRequest(wave, resume);
        relay.slowReply(wave, 3, "REPLY " + resume);
        awaitClient(slowLoop, [&] { return slow->quiet(3); });
        settled(9);

        step("retire");
        on(slowLoop, [&] { slow->disconnect(3); });
        relay.finishSlow();
        on(loop, [&] { group->closeGuests(false); });
        awaitClient(slowLoop, [&] { return slow->released(); });
        awaitClient(loop, [&] { return group->retired(false); });
        settled(2);
        step("quiet");
        ping("quiet");
        scenario.onlineBaseline(2, 6 + 11 * wave);
        paths();
    }

    std::printf("cr4 step=stop\n");
    on(loop, [&] { group->alice->disconnect(11); group->bob->disconnect(11); });
    awaitClient(loop, [&] { return group->alice->released() && group->bob->released(); });
    on(loop, [&] { group.reset(); checkedExit(loop, "C"); });
    on(slowLoop, [&] { slow.reset(); checkedExit(slowLoop, "S"); });
    clients.stop();
    reader.stop();
    std::printf("cr4 client-exit\n");
    scenario.onlineBaseline(0, 30);
    scenario.drain({}, 30, 42);
}

}  // namespace gateway
