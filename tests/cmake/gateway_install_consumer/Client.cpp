// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Client.h"

#include <functional>
#include <set>

namespace gateway {

void Gateway::checkClientPaths(std::thread::id clientOwner) const {
    management_.assertInLoopThread();
    const auto m = std::this_thread::get_id();
    GW_CHECK(options_.tcpClients && sessions_.size() == 2);
    GW_CHECK((options_.recovery || options_.sessions) ? owners_.size() >= 2 && owners_.size() <= 5 : owners_.size() == 2);
    const std::set threads{clientOwner, m, logicThread_, owners_.at(1), owners_.at(2)};
    GW_CHECK(threads.size() == 5);
    const std::hash<std::thread::id> hash;
    for (const char* player : {"alice", "bob"}) {
        const auto current = sessions_.findByPlayer(player);
        GW_CHECK(current && (options_.burst ? current->lastActivity() == now_ :
                            options_.sessions ? current->lastActivity() <= now_ :
                            current->lastActivity() == (options_.recovery ? now_ : epoch_)));
        const auto id = current->transportId();
        const auto& client = clients_.at(id.value);
        GW_CHECK(client.player == player && sessions_.findByTransport(id) == current);
        GW_CHECK(client.endpoint == current->endpoint() && client.binding.isCurrent() && client.binding.tracked());
        GW_CHECK(client.binding.transportId() == id && client.binding.sessionId() == current->sessionId());
        GW_CHECK(client.binding.generation() == current->binding().generation());
        GW_CHECK(owners_.at(id.value) == owners_.at(1) || owners_.at(id.value) == owners_.at(2));
        std::printf("%s path player=%s c=%zu m=%zu l=%zu n=%zu session=%llu transport=%llu "
                    "generation=%llu server=%u\n", options_.clientStage(), player, hash(clientOwner), hash(m), hash(logicThread_),
                    hash(owners_.at(id.value)), static_cast<unsigned long long>(client.binding.sessionId()),
                    static_cast<unsigned long long>(id.value),
                    static_cast<unsigned long long>(client.binding.generation()),
                    static_cast<unsigned>(server_.listenAddress().port()));
    }
}

void clientRoundTrip() {
    Scenario scenario({.tcpClients = true});
    net::EventLoopThread clientThread;
    auto& c = *clientThread.startLoop();
    std::unique_ptr<Client> alice, bob;
    const auto owner = on(c, [&] {
        alice = std::make_unique<Client>(c, scenario.address, "alice");
        bob = std::make_unique<Client>(c, scenario.address, "bob");
        alice->start();
        bob->start();
        return std::this_thread::get_id();
    });

    // Only the coordinator polls. Every predicate executes entirely on C.
    auto wait = [&](auto ready) {
        const auto deadline = Clock::now() + 5s;
        while (!on(c, ready)) {
            GW_CHECK(Clock::now() < deadline);
            std::this_thread::sleep_for(1ms);
        }
    };
    auto settle = [&](unsigned frame) {
        wait([&] { return alice->quiet(frame) && bob->quiet(frame); });
        std::printf("cr1 quiet frames=%u pending=0 bytes=0 timers=0\n", frame);
        scenario.onlineBaseline(2, 0);
    };

    settle(1);
    scenario.inspect([&](Gateway& gateway) { gateway.checkClientPaths(owner); });
    scenario.advance(100ms);
    on(c, [&] { alice->exchange("PING"); bob->exchange("PING"); });
    settle(2);
    scenario.advance(200ms);
    on(c, [&] { alice->exchange("ECHO"); bob->exchange("ECHO"); });
    settle(3);
    scenario.advance(300ms);
    on(c, [&] {
        const auto cast = alice->request("CAST");
        alice->expect(cast);
        bob->expect(cast);
        alice->send(cast);
    });
    settle(4);
    on(c, [&] { alice->disconnect(4); bob->disconnect(3); });
    wait([&] { return alice->released() && bob->released(); });
    on(c, [&] {
        alice.reset();
        bob.reset();
        GW_CHECK(c.attachedLifecycleNodeCount() == 0 && c.pendingLifecycleNodeCount() == 0);
        GW_CHECK(c.callbackExceptionCount() == 0 && c.pendingFunctorCount() == 0);
        std::printf("cr1 released nodes=0 weak=0 timers=0 bytes=0 exceptions=0\n");
    });
    clientThread.stop();
    std::printf("cr1 client-exit\n");
    scenario.onlineBaseline(0, 2);
    scenario.drain({}, 2, 5, 1);
}

}  // namespace gateway
