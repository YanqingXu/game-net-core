// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Client.h"
#include "Relay.h"

#include <gamenet/core/base/Logger.h>

namespace gateway {
namespace {

// Only one connector can be attempting a connection on C in these windows.
// The synchronous logger is diagnostic only. Never call back into TcpClient
// here. A later owner turn observes the decision after the handler returns.
struct Attempts {
    unsigned errors{}, timers{};
    Clock::time_point failedAt{};
};
thread_local Attempts attempts;

void diagnostic(const char* message, int length) {
    const std::string_view text(message, static_cast<std::size_t>(length));
    if (text.contains("Connector::handleError SO_ERROR = ") ||
        text.contains("Connector::handleWrite SO_ERROR = ")) {
        attempts.failedAt = Clock::now();
        std::printf("cr2 failed attempt=%u thread=%zu\n", ++attempts.errors,
                    std::hash<std::thread::id>{}(std::this_thread::get_id()));
    }
    std::fwrite(message, 1, text.size(), stderr);
}

void observeTimer(const net::EventLoopMetricSample& sample) {
    if (sample.event != net::EventLoopMetricEvent::TimersDrained) return;
    sample.loop->assertInLoopThread();
    // No connection timeouts. A receipt deadline firing would abort the test.
    GW_CHECK(sample.drainedWork == 1 && !sample.remainingWork);
    GW_CHECK(attempts.errors == 1 && ++attempts.timers == 1);
    GW_CHECK(Clock::now() - attempts.failedAt >= Client::backoff);
    std::printf("cr2 backoff epoch=1 drained=1 delay_ms=500\n");
}

}  // namespace

void clientRecovery() {
    using gamenet::base::Logger;
    Logger::setOutputFunction(diagnostic);
    Scenario scenario({.tcpClients = true, .recovery = true});
    Relay relay;
    net::EventLoopThread clientThread;
    auto& c = *clientThread.startLoop();
    std::unique_ptr<Client> alice, bob;
    const auto owner = on(c, [&] {
        c.setEventLoopMetricCallback(observeTimer);
        alice = std::make_unique<Client>(c, relay.address(), "alice", Client::Use::Recovery);
        bob = std::make_unique<Client>(c, scenario.address, "bob", Client::Use::Resident);
        std::printf("cr2 ports server=%u relay=%u\n", scenario.address.port(), relay.address().port());
        bob->start();
        return std::this_thread::get_id();
    });
    auto wait = [&](auto ready) {
        const auto deadline = Clock::now() + 6s;
        while (!on(c, ready)) {
            GW_CHECK(Clock::now() < deadline);
            std::this_thread::sleep_for(1ms);
        }
    };
    wait([&] { return bob->quiet(1); });
    scenario.onlineBaseline(1, 0);
    on(c, [&] { alice->start(); });

    for (unsigned epoch = 1; epoch <= 4; ++epoch) {
        relay.connect(scenario.address);
        relay.forward(epoch, 1);
        wait([&] { return alice->quiet(1); });
        scenario.onlineBaseline(2, epoch - 1);
        scenario.inspect([&](Gateway& gateway) { gateway.checkClientPaths(owner); });
        on(c, [&] { alice->exchange("ECHO"); });
        relay.forward(epoch, 2);
        wait([&] { return alice->quiet(2); });
        scenario.onlineBaseline(2, epoch - 1);

        on(c, [&] {
            if (epoch == 2 || epoch == 3) alice->retry(epoch == 3);
            alice->exchange("ECHO");
        });
        relay.forward(epoch, 3);
        wait([&] { return alice->armInterruption(epoch); });
        relay.retireUpstream();
        scenario.onlineBaseline(1, epoch);

        if (epoch % 2) relay.suspend(epoch);
        relay.interrupt(epoch);
        wait([&] { return alice->released(); });
        on(c, [&] {
            alice->checkOffline(epoch, epoch > 2);
            std::printf("cr2 offline epoch=%u weak=0 pending=0 bytes=0 receipt_timers=0\n", epoch);
        });

        if (epoch == 2) {
            // Give an unwanted automatic replacement a live listener.
            relay.requireSilent(epoch);
            relay.suspend(epoch);
            on(c, [&] { alice->start(); });
        }
        if (epoch <= 3) {
            wait([&] { return attempts.errors >= epoch && alice->released(); });
            on(c, [&] {
                GW_CHECK(attempts.errors == epoch && attempts.timers == (epoch > 1));
                alice->checkOffline(epoch, epoch > 1);
            });
        }
        if (epoch == 3) {
            alice->stopFromCoordinator();
            on(c, [&] {
                const auto elapsed = Clock::now() - attempts.failedAt;
                GW_CHECK(elapsed < Client::backoff && attempts.timers == 1);
                std::printf("cr2 stop epoch=3 cross_thread=1 elapsed_ms=%lld\n",
                            static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()));
            });
            relay.restore(epoch);
        }

        // One complete healthy exchange while the other route is unavailable
        // or stopped. The gateway's explicit clock advances only here.
        scenario.advance(epoch * 100ms);
        on(c, [&] { bob->exchange("PING"); });
        wait([&] { return bob->quiet(epoch + 1); });
        scenario.onlineBaseline(1, epoch);
        if (epoch >= 3) relay.requireSilent(epoch);
        on(c, [&] {
            alice->checkOffline(epoch, epoch > 1);
            GW_CHECK(attempts.errors == (epoch == 4 ? 3U : epoch));
            GW_CHECK(attempts.timers == (epoch > 1));
        });
        if (epoch <= 2) relay.restore(epoch);
        if (epoch == 2 || epoch == 3) on(c, [&] { alice->start(); });
    }

    on(c, [&] { bob->disconnect(5); });
    wait([&] { return bob->released(); });
    on(c, [&] {
        alice->checkOffline(4, 1);
        alice.reset();
        bob.reset();
        GW_CHECK(attempts.errors == 3 && attempts.timers == 1);
        GW_CHECK(!c.attachedLifecycleNodeCount() && !c.pendingLifecycleNodeCount());
        GW_CHECK(!c.callbackExceptionCount() && !c.pendingFunctorCount());
        std::printf("cr2 released nodes=0 weak=0 timers=0 bytes=0 exceptions=0\n");
    });
    clientThread.stop();
    std::printf("cr2 client-exit\n");
    scenario.onlineBaseline(0, 5);
    scenario.drain({}, 5, 12);
    Logger::setOutputFunction({});
}

}  // namespace gateway
