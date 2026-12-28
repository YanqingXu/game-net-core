// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Scenario.h"

namespace gateway {

// Called by M only after onlineSettled has reconciled both TCP witnesses,
// every output scope and the command and broadcast ledgers.
bool Gateway::pruneWave(std::size_t retired) {
    management_.assertInLoopThread();
    GW_CHECK(clients_.size() == 8 && sessions_.size() == 8 && retired % 34 == 0);
    GW_CHECK(2 * (retired / 34) == rebounds_ && highWater_ == retired / 34);
    if (retired == retired_) return true;
    GW_CHECK(retired == retired_ + 34 && players_.size() == 42 && guestSessions_.size() == 34);
    for (const auto& witness : guestSessions_) {
        if (!witness.expired()) return false;
    }
    for (std::size_t i = 8; i < players_.size(); ++i) {
        const auto id = retired_ + i + 1;
        GW_CHECK(!clients_.contains(id) && !sessions_.findByTransport({id}));
        GW_CHECK(!sessions_.findByPlayer(players_[i]) && connections_[i].expired() && endpoints_[i].expired());
        GW_CHECK(!scheduled_.contains(id) && !delivered_.contains(id) && owners_.erase(id) == 1);
    }
    guestSessions_.clear();
    connections_.resize(8);
    endpoints_.resize(8);
    players_.resize(8);
    retired_ = retired;
    std::printf("ol5 reclaimed=%zu rebounds=%zu witnesses=0 guestIndexes=0\n", retired_, rebounds_);
    return true;
}

namespace {
using Socket = std::unique_ptr<Peer>;
using Residents = std::array<Socket, 8>;

void ping(Residents& residents, const std::string& seq) {
    for (std::size_t i = 0; i < residents.size(); ++i) {
        residents[i]->exchange("PING " + seq + "-" + std::to_string(i));
    }
}

void load(Scenario& s, Residents& residents, std::size_t wave, const std::string& seq) {
#ifdef GATEWAY_SOAK_STORAGE
    storage::admitting(true);
#endif
    std::array<Socket, 32> guests;
    for (std::size_t i = 0; i < guests.size(); ++i) {
        guests[i] = std::make_unique<Peer>(s.address, i == 0 ? 16 * 1024 : 0);
        join(*guests[i], i == 0 ? "slow" : i == 1 ? "reset" : i == 2 ? "swap" : "guest" + std::to_string(i));
    }
    s.wait("40 players online", [](const auto& a) {
        return a.online == 40 && a.connections == 40 && a.baseConnections == 40 && !a.pendingScopes;
    });
#ifdef GATEWAY_SOAK_STORAGE
    storage::admitting(false);
#endif
    guests[0]->write(wire("bulk"));
    s.wait("slow output", [wave](const auto& a) { return a.highWater == wave; });
    s.checkSlowReader(true);
    s.sample("load");
    ping(residents, seq + "-0");
    s.checkSlowReader(true);
    guests[0]->expectBlocks();
    s.wait("output released", [](const auto& a) { return !a.pendingScopes; });
    s.checkSlowReader(false);
    // Burst across both owners. Check each actual socket, irrespective of
    // the order in which the two workers hand off to management.
    for (std::size_t i = 0; i < guests.size(); ++i)
        guests[i]->write(wire("G" + seq + "-" + std::to_string(i)));
    for (std::size_t i = 0; i < guests.size(); ++i)
        guests[i]->expect("REPLY G" + seq + "-" + std::to_string(i));
    s.wait("guest writes completed", [](const auto& a) {
        return !a.pendingScopes && a.unicasts + a.completedBroadcasts == a.bound + a.outputs;
    });
    guests[1]->abortiveClose();
    for (std::size_t i = 0; i < guests.size(); ++i)
        if (i != 1 && i != 2) guests[i]->finishWrite();
    s.wait("only swap remains", [](const auto& a) { return a.connections == 9 && a.baseConnections == 9; });
    for (int i = 0; i < 2; ++i) {
        auto next = std::make_unique<Peer>(s.address);
        join(*next, "swap");
        guests[2]->finish(true);
        guests[2] = std::move(next);
        guests[2]->exchange("R" + seq + "-" + std::to_string(i));
        s.wait("retire old binding", [](const auto& a) {
            return a.connections == 9 && a.baseConnections == 9 && !a.pendingScopes;
        });
    }
    guests[2]->finishWrite();
    s.wait("guest departure", [](const auto& a) { return a.connections == 8 && a.baseConnections == 8; });
}
}  // namespace

void soak(std::size_t waves, int pid) {
    GW_CHECK(waves == 3 || waves == 102);
#ifdef GATEWAY_PAGE_PROBE_SHORT
    constexpr auto ticks = 2U;
    constexpr auto interval = 500ms;
#else
    const auto ticks = waves == 3 ? 2U : 18U;
    constexpr auto interval = 2s;
#endif
    Peer::beginScenario();
    std::printf("ol5 pid=%d waves=%zu ticks=%u residents=8 guests=32\n", pid, waves, ticks);
    Scenario s({.continuous = true, .resources = true, .soak = true});
    Residents residents;
    for (std::size_t i = 0; i < residents.size(); ++i) {
        residents[i] = std::make_unique<Peer>(s.address);
        join(*residents[i], "resident" + std::to_string(i));
    }
    s.onlineBaseline(8, 0);
    s.sample("start");
#ifdef GATEWAY_SOAK_STORAGE
    storage::start();
#endif
    for (std::size_t wave = 1; wave <= waves; ++wave) {
        const auto start = Clock::now();
        const auto seq = std::to_string(1000 + wave);
        std::printf("ol5 wave=%zu\n", wave);
        load(s, residents, wave, seq);
        for (unsigned tick = 1; tick <= ticks; ++tick) {
            std::this_thread::sleep_until(start + tick * interval);
            const auto label = seq + "-" + std::to_string(100 + tick);
            ping(residents, label);
            const auto cast = "CAST " + label;
            residents[(tick - 1) % 8]->write(wire(cast));
            for (auto& peer : residents) peer->expect(cast);
            s.onlineBaseline(8, 34 * wave);
            s.sample("quiet");
        }
    }
    s.drain({residents[0].get(), residents[1].get(), residents[2].get(), residents[3].get(),
             residents[4].get(), residents[5].get(), residents[6].get(), residents[7].get()},
            8 + 34 * waves, (43 + 9 * ticks) * waves, ticks * waves);
#ifdef GATEWAY_SOAK_STORAGE
    storage::stop();
#endif
    s.sample("end");
}
}  // namespace gateway
