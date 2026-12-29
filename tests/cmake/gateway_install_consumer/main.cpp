// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Scenario.h"

#include <charconv>
#include <future>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace gateway {

void join(Peer& peer, const std::string& player) {
    peer.write(wire("JOIN " + player));
    peer.expect("JOINED " + player);
}

void owners() {
    Scenario scenario;
    Peer a(scenario.address);
    join(a, "alice");
    Peer b(scenario.address);
    join(b, "bob");
    a.exchange("a1");
    b.exchange("b1");
    a.write(wire("CAST 1"));
    a.expect("CAST 1");
    b.expect("CAST 1");
    scenario.drain({&a, &b}, 2, 3, 1);
}

static int processId() {
#ifdef _WIN32
    return _getpid();
#else
    return static_cast<int>(getpid());
#endif
}

void continuous(unsigned seconds) {
    const int pid = processId();
    std::printf("ol start pid=%d seconds=%u\n", static_cast<int>(pid), seconds);
    Scenario scenario({.continuous = true});
    Peer alice(scenario.address);
    join(alice, "alice");
    Peer bob(scenario.address);
    join(bob, "bob");
    scenario.onlineBaseline(2, 0);
    std::printf("ol ready\n");
    const auto begin = Clock::now();
    auto last = begin;
    for (std::size_t window = 1; ; ++window) {
        // Only this coordinator sleeps. Start the next window after the
        // previous ledger is settled, with no attempt to catch up on stalls.
        std::this_thread::sleep_until(last + 250ms);
        std::printf("ol window=%zu\n", window);
        const auto seq = std::to_string(window);
        alice.exchange("PING a" + seq);
        bob.exchange("PING b" + seq);
        alice.exchange("a" + seq);
        bob.exchange("b" + seq);
        const auto cast = "CAST " + seq;
        alice.write(wire(cast));
        alice.expect(cast);
        bob.expect(cast);
        scenario.onlineBaseline(2, 0);
        const auto now = Clock::now();
        GW_CHECK(now - last <= 5s);
        last = now;
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - begin);
        std::printf("ol completed=%zu elapsed_ms=%lld\n", window, static_cast<long long>(elapsed.count()));
        GW_CHECK(std::fflush(stdout) == 0 && !std::ferror(stdout));
        if (elapsed >= std::chrono::seconds(seconds)) {
            scenario.drain({&alice, &bob}, 2, 5 * window, window);
            std::printf("ol finished pid=%d windows=%zu\n", static_cast<int>(pid), window);
            GW_CHECK(std::fflush(stdout) == 0 && !std::ferror(stdout));
            return;
        }
    }
}

// A handler is already running when B arrives. Keep the old sockets
// readable until the coordinator has verified the absence of extra bytes.
static std::unique_ptr<Peer> replaceGuest(Scenario& scenario, Peer& alice, const std::string& seq,
                         Id first, std::size_t commands, std::size_t round) {
    Peer a(scenario.address);
    join(a, "guest");
    auto gate = scenario.armHandler();
    a.write(wire("HOLD " + seq));
    scenario.wait("A executing", [&](const auto&) { return gate->entered(); });
    alice.write(wire("PING a" + seq));
    scenario.wait("resident admitted", [&](const auto& s) {
        return s.submitted == commands + 2 && s.queueDepth == 1;
    });
    auto replace = [&](Peer& peer, Id id) {
        peer.write(wire("JOIN guest"));
        scenario.wait("guest pending", [id](const auto& s) { return s.attempt == id; });
        scenario.bind(id, true);
        peer.expect("JOINED guest");
    };
    Peer b(scenario.address);
    replace(b, first + 1);
    auto c = std::make_unique<Peer>(scenario.address);
    replace(*c, first + 2);
    gate->release();
    alice.expect("REPLY PING a" + seq);
    a.finish(true);
    b.finish(true);
    scenario.wait("two old transports and one revoked output", [=](const auto& s) {
        return s.disconnected == first - 1 && s.logicDrops == round &&
               s.online == 3 && s.connections == 3 && s.baseConnections == 3;
    });
    scenario.replayOffline();
    c->exchange("c" + seq);
    // The caller continues on C's original socket, including the idle probe.
    return c;
}

void churn(std::size_t rounds) {
    const auto pid = processId();
    std::printf("ol churn pid=%d rounds=%zu\n", pid, rounds);
    Scenario scenario({.continuous = true, .churn = true});
    Peer alice(scenario.address);
    join(alice, "alice");
    Peer bob(scenario.address);
    join(bob, "bob");
    scenario.onlineBaseline(2, 0);
    std::printf("ol ready\n");
    const auto begin = Clock::now();
    auto last = begin;
    auto elapsed = [&] {
        const auto now = Clock::now();
        GW_CHECK(now - last <= 5s);
        last = now;
        return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(now - begin).count());
    };
    std::size_t commands = 0;
    for (std::size_t n = 1; n <= rounds; ++n) {
        std::printf("ol round=%zu\n", n);
        const auto seq = std::to_string(n);
        const Id first = 4 * (n - 1) + 3;
        auto c = replaceGuest(scenario, alice, seq, first, commands, n);
        bob.exchange("PING b" + seq);
        std::printf("ol pulse=0 elapsed_ms=%lld\n", elapsed());
        if ((n - 1) % 25 == 0) {
            // Only the guest goes quiet. The real deadline is swept on M
            // before refreshing each resident, including the last heartbeat.
            for (int i = 1; i <= 20; ++i) {
                std::this_thread::sleep_for(250ms);
                const auto suffix = seq + "." + std::to_string(i);
                alice.exchange("PING a" + suffix);
                bob.exchange("PING b" + suffix);
                std::printf("ol pulse=%d elapsed_ms=%lld\n", i, elapsed());
            }
            commands += 40;
            c->finish(true);
        } else {
            c->finishWrite();
        }
        scenario.wait("C retired", [=](const auto& s) {
            return s.disconnected == first && s.online == 2 && s.connections == 2;
        });
        Peer d(scenario.address);
        join(d, "guest");
        d.exchange("d" + seq);
        d.abortiveClose();
        scenario.wait("fresh session reset", [=](const auto& s) {
            return s.disconnected == first + 1 && s.online == 2 && s.connections == 2;
        });
        alice.exchange("a" + seq);
        bob.exchange("b" + seq);
        const auto cast = "CAST " + seq;
        alice.write(wire(cast));
        alice.expect(cast);
        bob.expect(cast);
        commands += 8;
        scenario.onlineBaseline(2, 4 * n);
        std::printf("ol retired=%zu rebounds=%zu elapsed_ms=%lld\n", 4 * n, 2 * n, elapsed());
        GW_CHECK(std::fflush(stdout) == 0 && !std::ferror(stdout));
    }
    scenario.drain({&alice, &bob}, 2 + 4 * rounds, commands, rounds);
    std::printf("ol finished pid=%d rounds=%zu\n", pid, rounds);
    GW_CHECK(std::fflush(stdout) == 0 && !std::ferror(stdout));
}

void framing() {
    Scenario scenario({.burstBytes = 5 * wire("a1").size()});
    Peer a(scenario.address);
    const auto login = wire("JOIN alice");
    auto partial = [&](std::size_t size) {
        const auto observed = scenario.wait("partial input", [=](const auto& s) {
            return s.buffered == size;
        });
        GW_CHECK(observed.batches.empty() && observed.submitted == 0 && observed.bound == 0);
        std::printf("partial buffered=%zu frames=0\n", size);
    };
    a.write(login.substr(0, 2));
    partial(2);
    a.write(login.substr(2, 5));
    partial(7);
    a.write(login.substr(7));
    a.expect("JOINED alice");
    Peer b(scenario.address);
    join(b, "bob");
    auto burst = [](Peer& peer, const std::string& prefix) {
        std::string stream;
        for (int i = 1; i <= 5; ++i) stream += wire(prefix + std::to_string(i));
        peer.write(stream);
        for (int i = 1; i <= 5; ++i) peer.expect("REPLY " + prefix + std::to_string(i));
    };
    burst(a, "a");
    burst(b, "b");
    const auto state = scenario.wait("both bursts", [](const auto& s) { return s.outputs == 10; });
    const std::vector<std::size_t> expected{1, 2, 2, 1};
    GW_CHECK(state.batches.size() == 2 && state.buffered == 0);
    for (const auto& [id, batches] : state.batches) {
        GW_CHECK(batches == expected && state.continuations.at(id) == 2);
        std::printf("transport=%llu burst=2/2/1 continuations=2\n",
                    static_cast<unsigned long long>(id));
    }
    for (const auto* payload : {"CAST 11", "CAST 12"}) {
        b.write(wire(payload));
        a.expect(payload);
        b.expect(payload);
    }
    scenario.drain({&a, &b}, 2, 12, 2);
}

void binding() {
    Scenario scenario({.holdBinding = true});
    auto pending = [&](Peer& peer, std::string payload) {
        peer.write(wire("JOIN alice") + wire(payload));
        const auto s = scenario.wait("held binding", [](const auto& state) {
            return state.attempt != 0 && state.pendingFrames == 1;
        });
        GW_CHECK(s.online == 0 && s.pendingBytes == payload.size() && s.submitted == 0);
        return s.attempt;
    };
    for (int i = 0; i < 3; ++i) {
        Peer peer(scenario.address);
        auto attempt = pending(peer, "one");
        if (i == 0) {
            peer.close();
        } else {
            // Frame count overflows with just five bytes. Byte count
            // overflows on the second frame while a slot is still available.
            peer.write(i == 1 ? wire("x") + wire("y") : wire("123456"));
            peer.finish(true);
        }
        auto s = scenario.wait("pending connection retired", [](const auto& state) {
            return state.connections == 0 && state.baseConnections == 0;
        });
        GW_CHECK(s.pendingBytes == 0 && s.pendingFrames == 0 && s.online == 0);
        GW_CHECK(s.cancelled == static_cast<std::size_t>(i + 1));
        GW_CHECK(s.frameLimit == (i >= 1 ? 1U : 0U) && s.byteLimit == (i == 2 ? 1U : 0U));
        scenario.bind(attempt, false);
    }
    scenario.onlineBaseline(0, 3);
    Peer healthy(scenario.address);
    const auto attempt = pending(healthy, "good");
    healthy.write(wire("next"));
    const auto s = scenario.wait("pending limits", [](const auto& state) {
        return state.pendingFrames == 2 && state.pendingBytes == 8;
    });
    GW_CHECK(s.stale == 3 && s.bound == 0 && s.submitted == 0);
    scenario.bind(attempt, true);
    healthy.expect("JOINED alice");
    healthy.expect("REPLY good");
    healthy.expect("REPLY next");
    scenario.drain({&healthy}, 4, 2);
}

void idle() {
    Scenario scenario;
    Peer a(scenario.address);
    join(a, "alice");
    Peer b(scenario.address);
    join(b, "bob");
    scenario.advance(600ms);
    a.exchange("a1");
    b.exchange("b1");
    scenario.advance(1100ms);  // Both original 1000 ms deadlines have passed.
    a.exchange("a2");
    b.exchange("b2");
    scenario.advance(1800ms);
    b.exchange("b3");
    scenario.advance(2200ms, 1);
    a.finish(true);
    scenario.wait("one idle removal", [](const auto& s) {
        return s.online == 1 && s.disconnected == 1;
    });
    scenario.onlineBaseline(1, 1);
    scenario.advance(2400ms);
    b.exchange("b4");
    scenario.drain({&b}, 2, 6);
}

void replacement(Stage stage) {
    const bool broadcast = stage == Stage::Plan || stage == Stage::Dispatch;
    const bool pausedNetwork = stage == Stage::Owner || stage == Stage::Dispatch;
    Scenario scenario({.stage = stage});
    Peer old(scenario.address);
    join(old, "alice");
    Peer bob(scenario.address);
    join(bob, "bob");
    // Complete framing on the replacement connection before pausing any
    // network worker. It can share the old connection's owner.
    Peer next(scenario.address);
    next.write(wire("JOIN alice"));
    const auto pending = scenario.wait("second JOIN", [=](const auto& s) {
        return s.attempt != 0 && (stage != Stage::Queued || s.gateEntered);
    });
    GW_CHECK(pending.online == 2 && pending.bound == 2 && pending.submitted == 0);
    if (broadcast) bob.write(wire("CAST old"));
    else old.write(wire("old"));
    if (stage == Stage::Dispatch) bob.expect("CAST old");
    scenario.wait("old work held", [](const auto& s) { return s.readyToReplace; });
    scenario.bind(pending.attempt, true);

    auto lateDisconnect = [&] {
        old.finish(true);
        const auto state = scenario.wait("old transport retired", [](const auto& s) {
            return s.lateDisconnects == 1 && s.connections == 2 && s.baseConnections == 2;
        });
        GW_CHECK(state.bound == 3 && state.online == 2 && state.disconnected == 1);
    };
    if (!pausedNetwork) lateDisconnect();
    scenario.resume(stage);
    if (pausedNetwork) lateDisconnect();
    next.expect("JOINED alice");
    if (stage == Stage::Plan) bob.expect("CAST old");

    scenario.wait("one original cancellation", [=](const auto& s) {
        if (broadcast) {
            return s.offlineTargets == 1 && s.completedBroadcasts == 1 && s.outstandingTasks == 0;
        }
        return s.logicDrops + s.managementDrops + s.ownerDrops == 1;
    });
    if (stage == Stage::Dispatch) scenario.onlineBaseline(2, 1);
    next.exchange("new");
    bob.exchange("healthy");
    if (broadcast) {
        bob.write(wire("CAST new"));
        next.expect("CAST new");
        bob.expect("CAST new");
    }
    scenario.drain({&next, &bob}, 3, broadcast ? 4 : 3, broadcast ? 2 : 0);
}

void slowReader() {
    Scenario scenario({.pressure = Pressure::SlowReader});
    Peer slow(scenario.address, 16 * 1024);
    join(slow, "slow");
    Peer healthy(scenario.address);
    join(healthy, "healthy");
    slow.write(wire("bulk"));
    scenario.wait("high water", [](const auto& s) { return s.highWater == 1; });
    scenario.checkSlowReader(true);
    for (auto request : {"one", "two", "three"}) healthy.exchange(request);
    scenario.checkSlowReader(true);
    slow.expectBlocks();
    scenario.wait("output drained", [](const auto& s) { return s.pendingScopes == 0; });
    scenario.checkSlowReader(false);
    slow.exchange("resumed");
    healthy.exchange("still-live");
    scenario.drain({&slow, &healthy}, 2, 6);
}

void queueAdmission() {
    Scenario scenario({.pressure = Pressure::LogicQueue});
    Peer healthy(scenario.address);
    join(healthy, "healthy");
    Peer rejected(scenario.address);
    join(rejected, "rejected");
    scenario.holdLogic();
    healthy.write(wire("first"));
    scenario.wait("one command admitted", [](const auto& s) {
        return s.queueDepth == 1 && s.queueBytes == 5 && s.submitted == 1;
    });
    rejected.write(wire("denied"));
    rejected.finish(true);
    const auto state = scenario.wait("overloaded peer retired", [](const auto& s) {
        return s.queueFull == 1 && s.online == 1 && s.disconnected == 1 && s.baseConnections == 1;
    });
    GW_CHECK(state.queueDepth == 1 && state.queueBytes == 5 && state.outputs == 0);
    scenario.releaseLogic();
    healthy.expect("REPLY first");
    healthy.exchange("after");
    scenario.drain({&healthy}, 2, 2);
}

void emptyDrain() {
    Scenario scenario;
    scenario.drain({}, 0, 0);
}

void idleDrain() {
    Scenario scenario;
    Peer alice(scenario.address);
    join(alice, "alice");
    Peer bob(scenario.address);
    join(bob, "bob");
    scenario.drain({&alice, &bob}, 2, 0);
}

void outputDrain() {
    Scenario scenario({.pressure = Pressure::SlowReader});
    Peer slow(scenario.address, 16 * 1024);
    join(slow, "slow");
    Peer healthy(scenario.address);
    join(healthy, "healthy");
    slow.write(wire("bulk"));
    scenario.wait("drain high water", [](const auto& s) { return s.highWater == 1; });
    scenario.checkSlowReader(true);
    scenario.drain({&slow, &healthy}, 2, 1, 0, &slow);
}

void rebindDuringDrain() {
    Scenario scenario({.stage = Stage::Management, .pressure = Pressure::SlowReader});
    Peer old(scenario.address);
    join(old, "alice");
    Peer slow(scenario.address, 16 * 1024);
    join(slow, "slow");
    Peer next(scenario.address);
    next.write(wire("JOIN alice"));
    const auto pending = scenario.wait("replacement join", [](const auto& s) {
        return s.attempt != 0 && s.online == 2;
    });
    // Preserve the original reply through both rebind and drain admission.
    old.write(wire("old"));
    scenario.wait("original output on M", [](const auto& s) { return s.outputs == 1; });
    slow.write(wire("bulk"));
    scenario.wait("original reply and slow reader", [](const auto& s) {
        return s.highWater == 1 && s.readyToReplace;
    });
    scenario.checkSlowReader(true);
    scenario.bind(pending.attempt, true);
    old.finish(true);
    next.expect("JOINED alice");
    scenario.wait("old TCP and base retired", [](const auto& s) {
        return s.disconnected == 1 && s.lateDisconnects == 0 && s.baseConnections == 2 && s.online == 2;
    });
    next.exchange("fresh");
    scenario.checkSlowReader(true);
    scenario.drain({&next, &slow}, 3, 3, 0, &slow);
}

}  // namespace gateway

static void runScenario(const char* name) {
    gateway::Peer::beginScenario();
    const std::string_view scenario = name;
    std::printf("gateway scenario=%s\n", name);
    if (scenario == "owners") gateway::owners();
    else if (scenario == "framing") gateway::framing();
    else if (scenario == "binding") gateway::binding();
    else if (scenario == "idle") gateway::idle();
    else if (scenario == "queued") gateway::replacement(gateway::Stage::Queued);
    else if (scenario == "handler") gateway::replacement(gateway::Stage::Handler);
    else if (scenario == "management") gateway::replacement(gateway::Stage::Management);
    else if (scenario == "owner") gateway::replacement(gateway::Stage::Owner);
    else if (scenario == "plan") gateway::replacement(gateway::Stage::Plan);
    else if (scenario == "dispatch") gateway::replacement(gateway::Stage::Dispatch);
    else if (scenario == "slow-reader") gateway::slowReader();
    else if (scenario == "queue-tcp") gateway::queueAdmission();
    else if (scenario == "queue-limits") gateway::logicPressure();
    else if (scenario == "broadcast-limits") gateway::broadcastPressure();
    else if (scenario == "handoff") gateway::handoffPressure();
    else if (scenario == "drain-empty") gateway::emptyDrain();
    else if (scenario == "drain-idle") gateway::idleDrain();
    else if (scenario == "drain-output") gateway::outputDrain();
    else if (scenario == "timeout") gateway::forcedStop(false);
    else if (scenario == "upgrade") gateway::forcedStop(true);
    else if (scenario == "pending-stop") gateway::pendingStop();
    else if (scenario == "rebind-stop") gateway::rebindDuringDrain();
    else if (scenario == "interrupted") gateway::interruptedStop();
    else GW_CHECK(false && "unknown gateway scenario");
    std::printf("gateway finished=%s\n", name);
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    gamenet::net::sockets::ensureInitialized();
#ifdef GATEWAY_RSS_PROBE
    GW_CHECK(argc == 2 && std::string_view(argv[1]) == "--cr63-probe");
#ifdef __SANITIZE_THREAD__
    constexpr unsigned tsan = 1;
#else
    constexpr unsigned tsan = 0;
#endif
    std::printf("cr63 pid=%d tsan=%u\n", gateway::processId(), tsan);
    gateway::clientEndurance(1, gateway::processId());
    return 0;
#endif
    const auto option = argc == 2 ? std::string_view(argv[1]) : std::string_view{};
    if (option == "--cr1" || option == "--cr2" || option == "--cr3" || option == "--cr4" || option == "--cr5") {
        const auto pid = gateway::processId();
        const auto mode = argv[1] + 2;
        std::printf("%s start pid=%d\n", mode, pid);
        if (option == "--cr1") gateway::clientRoundTrip();
        else if (option == "--cr2") gateway::clientRecovery();
        else if (option == "--cr3") gateway::clientSessions();
        else if (option == "--cr4") gateway::clientBurst();
        else gateway::clientRestart();
        std::printf("%s finished pid=%d\n", mode, pid);
        GW_CHECK(std::fflush(stdout) == 0 && !std::ferror(stdout));
        return 0;
    }
    if (argc == 2) {
        runScenario(argv[1]);
        return 0;
    }
    GW_CHECK(argc >= 3);
    const std::string_view argument(argv[2]);
    unsigned count{};
    const auto parsed = std::from_chars(argument.data(), argument.data() + argument.size(), count);
    GW_CHECK(parsed.ec == std::errc{} && parsed.ptr == argument.data() + argument.size() && count > 0);
#ifdef GATEWAY_RECOVERY_PROBE
#if defined(_WIN32) && defined(GATEWAY_RECOVERY_STORAGE)
    if (argc == 4 && std::string_view(argv[1]) == "--cr62-probe") {
        const std::string_view study(argv[3]);
        GW_CHECK((study == "mixed" && count == 62) ||
                 ((study == "residents" || study == "shift") && count == 13));
        gateway::clientEndurance(count, gateway::processId(), study);
        return 0;
    }
#endif
    if (argc == 3 && std::string_view(argv[1]) == "--cr61-probe") {
#else
    if (argc == 3 && std::string_view(argv[1]) == "--cr6") {
#endif
        gateway::clientEndurance(count, gateway::processId());
        return 0;
    }
    if (argc == 3 && std::string_view(argv[1]) == "--online") {
        gateway::continuous(count);
        return 0;
    }
    if (argc == 3 && std::string_view(argv[1]) == "--churn") {
        gateway::churn(count);
        return 0;
    }
    if (argc == 3 && std::string_view(argv[1]) == "--pressure") {
        gateway::overload(count, gateway::processId());
        return 0;
    }
#ifdef GATEWAY_PAGE_PROBE
    if (argc == 3 && std::string_view(argv[1]) == "--probe-pages") {
        gateway::soak(count, gateway::processId());
        return 0;
    }
#elif !defined(GATEWAY_ALLOCATION_PROBE)
    if (argc == 3 && std::string_view(argv[1]) == "--soak") {
        gateway::soak(count, gateway::processId());
        return 0;
    }
#endif
#ifdef GATEWAY_ALLOCATION_PROBE
    if (argc == 3 && (std::string_view(argv[1]) == "--probe-original" ||
                      std::string_view(argv[1]) == "--probe-batched")) {
        gateway::probe::select(std::string_view(argv[1]) == "--probe-original");
#else
    if (argc == 3 && std::string_view(argv[1]) == "--resources") {
#endif
        gateway::overload(count, gateway::processId(), true);
        return 0;
    }
    // The driver supplies the installed project's full CTest selection.
    GW_CHECK(argc >= 4 && std::string_view(argv[1]) == "--mixed");
    using namespace std::chrono;
    const auto started = steady_clock::now();
    const auto scenarios = static_cast<std::size_t>(argc - 3);
    for (std::size_t round = 0; ; ++round) {
        std::printf("mixed cycle=%zu\n", round + 1);
        for (std::size_t i = 0; i < scenarios; ++i) runScenario(argv[3 + (i + round) % scenarios]);
        const auto elapsed = steady_clock::now() - started;
        std::printf("mixed completed=%zu elapsed_ms=%lld\n", round + 1,
                    static_cast<long long>(duration_cast<milliseconds>(elapsed).count()));
        if (elapsed >= std::chrono::seconds(count)) break;
    }
}
