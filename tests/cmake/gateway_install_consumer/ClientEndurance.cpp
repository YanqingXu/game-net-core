// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Client.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace gateway {

void Gateway::checkResidents(unsigned pulses) const {
    management_.assertInLoopThread();
    GW_CHECK(options_.endurance && running_ && seen_.submitted == 2 * pulses && seen_.outputs == seen_.submitted);
    GW_CHECK(owners_.size() == 2 && clients_.size() == 2 && players_.size() == 2);
    GW_CHECK(connections_.size() == 2 && endpoints_.size() == 2 && timers_.empty());
    GW_CHECK(seen_.batches.empty() && seen_.continuations.empty() && progress_.empty());
    GW_CHECK(reserved_.empty() && !heldOutput_ && !heldPlan_ && !seen_.disconnected);
    GW_CHECK(sent_ == 2 + seen_.outputs && !management_.callbackExceptionCount());
    for (Id id : {1, 2}) {
        const auto& client = clients_.at(id);
        GW_CHECK(client.binding.sessionId() == id && client.binding.generation() == id);
        GW_CHECK(client.player == (id == 1 ? "alice" : "bob"));
        GW_CHECK(client.endpoint == endpoints_.at(id-1).lock());
        GW_CHECK(client.connection.lock() == connections_.at(id-1).lock());
        const auto current = sessions_.findByPlayer(client.player);
        GW_CHECK(current && Clock::now() - current->lastActivity() < 30s);
    }
}

namespace {

long long micros(Clock::time_point start) {
    return static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count());
}

// The supervisor acknowledges only the coordinator. No loop holds a
// reference to the output buffers or waits for the sampler.
void checkpoint(Clock::time_point start, unsigned ticket, unsigned live) {
#ifdef GATEWAY_RECOVERY_PROBE
    recoverySample(ticket);
#endif
    char heap[80]{};
#ifdef _WIN32
    HEAP_SUMMARY info{};
    info.cb = sizeof(info);
    GW_CHECK(::HeapSummary(::GetProcessHeap(), 0, &info));
    const int n = std::snprintf(heap, sizeof(heap), " heap=%zu/%zu", info.cbAllocated, info.cbCommitted);
    GW_CHECK(n > 0 && static_cast<std::size_t>(n) < sizeof(heap));
#endif
    char storage[192]{};
#ifdef GATEWAY_RECOVERY_STORAGE
    recovery_storage::sample(storage, sizeof(storage));
#endif
    std::printf("cr6 sample=%u us=%lld live=%u%s%s\n", ticket, micros(start), live, heap, storage);
    GW_CHECK(std::fflush(stdout) == 0 && !std::ferror(stdout) && std::getchar() == '\n');
}

void runCase(unsigned window, unsigned stage, int pid) {
    constexpr std::array cases{clientRoundTrip, clientRecovery, clientSessions, clientBurst, clientRestart};
    Peer::beginScenario();
    std::fprintf(stderr, "cr6 native pid=%d window=%u stage=%u\n", pid, window, stage);
    const auto started = Clock::now();
    std::printf("cr6 case window=%u stage=%u\n", window, stage);
    std::printf("cr%u start pid=%d\n", stage, pid);
#ifdef GATEWAY_RECOVERY_STORAGE
    recovery_storage::begin();
#endif
    cases.at(stage-1)();
#ifdef GATEWAY_RSS_PROBE
    if (stage == 4) recovery_storage::inspectRss("held");
#endif
#ifdef GATEWAY_RECOVERY_STORAGE
    recovery_storage::finish();
#endif
    std::printf("cr%u finished pid=%d\n", stage, pid);
    const auto elapsed = micros(started);
    GW_CHECK(elapsed > 0 && elapsed <= 30'000'000);
    std::printf("cr6 done window=%u stage=%u elapsed_us=%lld\n", window, stage, elapsed);
    std::fprintf(stderr, "cr6 end-native pid=%d window=%u stage=%u\n", pid, window, stage);
    GW_CHECK(std::fflush(stderr) == 0 && !std::ferror(stderr));
}

}  // namespace

void clientEndurance(unsigned windows, int pid, std::string_view study) {
#ifdef GATEWAY_RECOVERY_PROBE
    GW_CHECK(!study.empty() || (windows >= 8 && windows <= 24));
    const bool minute = !study.empty();
    if (minute) std::printf("cr62 study=%.*s pid=%d\n", static_cast<int>(study.size()), study.data(), pid);
#else
    GW_CHECK(study.empty() && (windows == 1 || windows == 62));
    const bool minute = windows == 62;
#endif
    const auto origin = Clock::now();
    std::printf("cr6 start pid=%d windows=%u\n", pid, windows);
    Scenario residents({.tcpClients = true, .endurance = true});
    net::EventLoopThread clients;
    auto& c = *clients.startLoop();
    std::unique_ptr<Client> alice, bob;
    auto wait = [&](auto ready) {
        const auto deadline = Clock::now() + 5s;
        while (!on(c, ready)) {
            GW_CHECK(Clock::now() < deadline);
            std::this_thread::sleep_for(1ms);
        }
    };
    const auto owner = on(c, [&] {
#ifdef GATEWAY_RECOVERY_STORAGE
        recovery_storage::markResident();
#endif
        alice = std::make_unique<Client>(c, residents.address, "alice", Client::Use::Endurance);
        bob = std::make_unique<Client>(c, residents.address, "bob", Client::Use::Endurance);
        alice->start();
        return std::this_thread::get_id();
    });
    wait([&] { return alice->quiet(1); });
    on(c, [&] { bob->start(); });
    unsigned pulses = 0;
    auto settle = [&] {
        wait([&] { return alice->quiet(pulses+1) && bob->quiet(pulses+1); });
        residents.onlineBaseline(2, 0);
        residents.inspect([&](Gateway& server) {
            if (!pulses) server.checkClientPaths(owner);
            server.checkResidents(pulses);
        });
#if defined(_WIN32) && defined(GATEWAY_RECOVERY_PROBE) && defined(GATEWAY_RECOVERY_STORAGE)
        if (!pulses && minute) recovery_storage::reportOwners();
#endif
        checkpoint(origin, pulses, 2);
    };
    settle();
    for (unsigned window = 1; window <= windows; ++window) {
        const auto start = Clock::now();
        auto pulse = [&] {
            std::printf("cr6 pulse window=%u seq=%u\n", window, ++pulses);
            on(c, [&] {
                alice->exchange("PING");
                bob->exchange("PING");
            });
            settle();
        };
#if defined(_WIN32) && defined(GATEWAY_RECOVERY_PROBE) && defined(GATEWAY_RECOVERY_STORAGE)
        if (study == "residents") {
            for (int tick = 1; tick <= 20; ++tick) {
                std::this_thread::sleep_until(start + 3s * tick);
                pulse();
            }
            GW_CHECK(Clock::now() >= start + 60s && Clock::now()-start < 65s);
            continue;
        }
        if (study == "shift") std::this_thread::sleep_until(start + 15s);
#endif
        for (unsigned stage = 1; stage <= 5; ++stage) {
            runCase(window, stage, pid);
            // Let OS thread teardown settle before sampling the original pair.
            std::this_thread::sleep_for(50ms);
            pulse();
        }
        const auto afterCases = Clock::now();
        const int ticks = windows == 1 ? 1 : 15;
        const auto end = minute ? start + 60s : afterCases + ticks * 100ms;
        GW_CHECK(afterCases < end);
        for (int tick = 1; tick <= ticks; ++tick) {
            std::this_thread::sleep_until(afterCases + (end-afterCases)*tick/ticks);
            pulse();
        }
        GW_CHECK(Clock::now() >= end && Clock::now()-start < 65s);
    }
    on(c, [&] { alice->disconnect(pulses+1); bob->disconnect(pulses+1); });
    wait([&] { return alice->released() && bob->released(); });
    on(c, [&] {
        alice.reset();
        bob.reset();
        GW_CHECK(!c.attachedLifecycleNodeCount() && !c.pendingLifecycleNodeCount());
        GW_CHECK(!c.callbackExceptionCount() && !c.pendingFunctorCount());
    });
    clients.stop();
    std::printf("cr6 released nodes=0 weak=0 timers=0 exceptions=0\n");
    residents.onlineBaseline(0, 2);
    residents.drain({}, 2, 2*pulses);
    checkpoint(origin, pulses+1, 0);
    std::printf("cr6 finished pid=%d pulses=%u\n", pid, pulses);
    GW_CHECK(std::fflush(stdout) == 0 && !std::ferror(stdout));
}

}  // namespace gateway
