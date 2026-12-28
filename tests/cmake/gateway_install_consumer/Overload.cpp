// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Scenario.h"

#include <array>

namespace gateway {
namespace {

// No gate can depend on work in the paused loop. The coordinator can
// release each gate directly, independent of executor capacity.
void slowReader(Scenario& scenario, Peer& a, Peer& b, std::size_t round, const std::string& seq) {
    Peer slow(scenario.address, 16 * 1024);
    join(slow, "slow");
    slow.write(wire("bulk"));
    scenario.wait("high water", [round](const auto& s) { return s.highWater == round; });
    scenario.checkSlowReader(true);
    scenario.sample("load");
    a.exchange("PING slowA" + seq);
    b.exchange("PING slowB" + seq);
    scenario.checkSlowReader(true);
    slow.expectBlocks();
    scenario.wait("all output released", [](const auto& s) { return !s.pendingScopes; });
    scenario.checkSlowReader(false);
    slow.exchange("resume");
    slow.finishWrite();
}

void burst(Scenario& scenario, Peer& healthy, std::size_t round, bool bytes, const std::string& seq) {
    const auto label = std::string(bytes ? "bytes" : "count") + seq;
    const std::size_t depth = bytes ? 2 : 4;
    const std::size_t size = bytes ? 32 : 8;
    const auto rejected = 2 * round - (bytes ? 0U : 1U);
    Peer producer(scenario.address);
    join(producer, "producer");
    Peer excess(scenario.address);
    join(excess, "excess");
    const auto gates = scenario.armQueue();
    const auto ping = "PING " + label;
    healthy.write(wire(ping));
    scenario.wait("resident in handler", [&](const auto&) { return gates->handling.entered(); });
    std::string frames;
    for (std::size_t i = 0; i < depth; ++i) frames += wire(std::string(size, static_cast<char>('A' + i)));
    producer.write(frames);
    scenario.wait("burst filled queue", [=](const auto& s) {
        return s.queueDepth == depth && s.queueBytes == depth * size;
    });
    excess.write(wire("deny"));
    excess.finish(true);
    scenario.wait("excess disconnected", [=](const auto& s) {
        return s.queueFull == rejected && s.online == 3 && s.connections == 3;
    });
    auto check = [&] {
        scenario.inspect([&](Gateway& g) { g.checkFull(depth, depth * size, rejected); });
    };
    check();
    scenario.sample("load");
    gates->handling.release();
    // The committed reply goes through M and its real TCP owner. The
    // next tick cannot drain a single queued byte before this second check.
    healthy.expect("REPLY " + ping);
    scenario.wait("resident output posted", [&](const auto&) { return gates->posted.entered(); });
    check();
    gates->posted.release();
    for (std::size_t i = 0; i < depth; ++i) {
        producer.expect("REPLY " + std::string(size, static_cast<char>('A' + i)));
    }
    producer.exchange("resume");
    producer.finishWrite();
    Peer retry(scenario.address);
    join(retry, "excess");
    retry.exchange("deny");
    retry.finishWrite();
}

void partialCast(Scenario& scenario, Peer& a, Peer& b, const std::string& seq) {
    auto gate = scenario.inspect([](Gateway& g) { return g.pauseFirstOwner(); });
    scenario.wait("first network owner held", [&](const auto&) { return gate->entered(); });
    scenario.inspect([](Gateway& g) { g.reserveFirstOwner(); });
    auto check = [&](bool released) {
        scenario.wait("partial dispatch", [&](const auto&) {
            return scenario.inspect([&](Gateway& g) { return g.checkPartial(released); });
        });
    };
    const auto cast = "CAST p" + seq;
    b.write(wire(cast));
    b.expect(cast);
    check(false);
    scenario.sample("load");
    b.exchange("PING cast" + seq);
    check(false);
    gate->release();
    a.expect("reserve-hold");
    check(true);
}

class Progress {
public:
    long long stamp() {
        const auto now = Clock::now();
        GW_CHECK(now - last_ <= 5s);
        last_ = now;
        return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(now - begin_).count());
    }
private:
    const Clock::time_point begin_{Clock::now()};
    Clock::time_point last_{begin_};
};

void cluster(Scenario& scenario, Peer& a, Peer& b, const std::string& seq, Progress& progress) {
    std::array<std::unique_ptr<Peer>, 8> idle;
    for (std::size_t i = 0; i < idle.size(); ++i) {
        idle[i] = std::make_unique<Peer>(scenario.address);
        join(*idle[i], "idle" + std::to_string(i));
    }
    // Receipt can precede the owner's send record and IOCP completion.
    // Wait only on the coordinator. No new request enters until the marker.
    scenario.wait("cohort login settlement", [](const auto& s) {
        return s.online == 10 && s.connections == 10 && s.baseConnections == 10 &&
               s.unicasts + s.completedBroadcasts == s.bound + s.outputs && !s.pendingScopes;
    });
    scenario.inspect([](Gateway& g) { g.beginExpiry(); });
    scenario.sample("load");
    for (int i = 1; i <= 24; ++i) {
        if (i <= 20) {
            std::this_thread::sleep_for(250ms);
        } else {
            scenario.inspect([i](Gateway& g) { g.expirePair(2 * (24 - i)); });
        }
        const auto suffix = seq + "." + std::to_string(i);
        a.exchange("PING eA" + suffix);
        b.exchange("PING eB" + suffix);
        std::printf("ol3 pulse=%d elapsed_ms=%lld\n", i, progress.stamp());
    }
    for (auto& peer : idle) peer->finish(true);
    scenario.wait("idle group retired", [](const auto& s) { return s.online == 2 && s.connections == 2; });
    Peer retry(scenario.address);
    join(retry, "idle0");
    retry.exchange("fresh");
    retry.finishWrite();
}

}  // namespace

void overload(std::size_t rounds, int pid, bool resources) {
    std::printf("ol3 start pid=%d rounds=%zu\n", pid, rounds);
    Scenario scenario({.pressure = Pressure::Isolation, .continuous = true, .resources = resources});
    Peer alice(scenario.address);
    join(alice, "alice");
    Peer bob(scenario.address);
    join(bob, "bob");
    scenario.onlineBaseline(2, 0);
    std::printf("ol ready\n");
    scenario.sample("start");
    Progress progress;
    std::size_t retired = 0;
    for (std::size_t n = 1; n <= rounds; ++n) {
        auto seq = std::to_string(n);
        if (resources) {
            GW_CHECK(seq.size() <= 8);
            seq.insert(0, 8 - seq.size(), '0');
        }
        auto phase = [&](const char* name, std::size_t temporary, auto run) {
            const auto key = name + seq;
            std::printf("ol3 phase=%s\n", key.c_str());
            run();
            retired += temporary;
            scenario.wait("only residents", [&](const auto& s) {
                return s.disconnected == retired && s.connections == 2 && s.baseConnections == 2 && s.online == 2;
            });
            alice.exchange("a" + key);
            bob.exchange("b" + key);
            const auto cast = "CAST " + key;
            alice.write(wire(cast));
            alice.expect(cast);
            bob.expect(cast);
            scenario.onlineBaseline(2, retired);
            scenario.sample("quiet");
            std::printf("ol3 settled=%s elapsed_ms=%lld\n", key.c_str(), progress.stamp());
            GW_CHECK(std::fflush(stdout) == 0 && !std::ferror(stdout));
        };
        phase("slow", 1, [&] { slowReader(scenario, alice, bob, n, seq); });
        phase("count", 3, [&] { burst(scenario, alice, n, false, seq); });
        phase("bytes", 3, [&] { burst(scenario, bob, n, true, seq); });
        phase("cast", 0, [&] { partialCast(scenario, alice, bob, seq); });
        phase("expiry", 9, [&] { cluster(scenario, alice, bob, seq, progress); });
    }
    scenario.drain({&alice, &bob}, 2 + retired, 82 * rounds, 6 * rounds);
    std::printf("ol3 finished pid=%d rounds=%zu\n", pid, rounds);
    scenario.sample("end");
    GW_CHECK(std::fflush(stdout) == 0 && !std::ferror(stdout));
}

}  // namespace gateway
