// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Client.h"

#include <gamenet/core/base/Logger.h>

namespace gateway {

bool Client::resume(unsigned grant) {
    loop_.assertInLoopThread();
    GW_CHECK(use_ == Use::Restart && epoch_ == 1 && released() && !tcp_.retry());
    if (grant != 2 || player_ != "alice") return false;
    reason_ = Reason::GracefulShutdown;
    start();
    return true;
}

bool Client::outstanding() const {
    loop_.assertInLoopThread();
    GW_CHECK(use_ == Use::Restart && epoch_ == 1 && !tcp_.retry());
    const bool join = player_ == "pending";
    GW_CHECK(phase_ == (join ? Phase::Joining : Phase::Online));
    GW_CHECK(sent_ == received_ + 1 && received_ == (join ? 0U : 1U));
    GW_CHECK(pending_ && !pending_->offset && !witness_.expired() && !framer_->bufferedBytes());
    return tcp_.connection()->pendingOutputBytes() == 0;
}

void Client::awaitServerClose() {
    loop_.assertInLoopThread();
    GW_CHECK(player_ == "alice" ? outstanding() : player_ == "bob" && quiet(1));
    phase_ = Phase::Closing;
    reason_ = Reason::PeerEof;
}

void Client::cancelForQuit() {
    GW_CHECK(outstanding() && loop_.phase() == net::EventLoopPhase::Running);
    retireExpectation();
    phase_ = Phase::Closing;
    reason_ = Reason::ForcedShutdown;
    std::printf("cr5 cancelled player=%s epoch=1 frame=%u timers=0\n", player_.c_str(), sent_);
}

void Client::closeForQuit() {
    loop_.assertInLoopThread();
    GW_CHECK(loop_.phase() == net::EventLoopPhase::Quiescing && phase_ == Phase::Closing);
    // Stopping the connector does not retire an established transport.
    auto connection = tcp_.connection();
    GW_CHECK(connection && connection->connected() && connection->tryForceClose() == PostResult::Accepted);
}

namespace {

template<class Predicate>
void waitFor(Predicate ready) {
    const auto deadline = Clock::now() + 5s;
    while (!ready()) {
        GW_CHECK(Clock::now() < deadline);
        std::this_thread::sleep_for(1ms);
    }
}

// The owner publishes only copyable controls at the first gate. No calls
// through the borrowed loop pointer are allowed beyond this boundary.
struct ExitPair {
    explicit ExitPair(char owner) : name(owner) {}

    const char name;
    std::promise<net::EventLoop*> started;
    TestGate running, sealed;
    std::array<net::TcpClientControl, 2> controls;

    void run(net::EventLoop& loop) {
        std::size_t lifecycles = 0;
        loop.setEventLoopMetricCallback([&](const net::EventLoopMetricSample& sample) {
            sample.loop->assertInLoopThread();
            GW_CHECK(sample.event != net::EventLoopMetricEvent::TimersDrained);
            if (sample.event == net::EventLoopMetricEvent::LifecycleNodesDrained) lifecycles += sample.drainedWork;
        });
        started.set_value(&loop);
        loop.loop();
        GW_CHECK(loop.phase() == net::EventLoopPhase::Shutdown && lifecycles >= 2);
        GW_CHECK(!loop.pendingFunctorCount() && !loop.pendingControlSourceCount());
        GW_CHECK(!loop.pendingLifecycleNodeCount() && !loop.callbackExceptionCount());
        loop.setEventLoopMetricCallback({});
    }

    void pause(net::TcpClientControl a, net::TcpClientControl b) {
        controls = {a, b};
        std::printf("cr5 window owner=%c first=%s second=%s thread=%zu\n", name,
                    name == 'X' ? "request" : "backoff", name == 'X' ? "binding" : "connect",
                    std::hash<std::thread::id>{}(std::this_thread::get_id()));
        running.pause();
    }

    void quit(net::EventLoop& loop) {
        GW_CHECK(loop.pendingLifecycleNodeCount() >= 2);
        loop.quit();
        loop.quit();
        GW_CHECK(loop.phase() == net::EventLoopPhase::Quiescing);
        sealed.pause();
    }

    void retired(net::EventLoop& loop) const {
        GW_CHECK(!loop.attachedLifecycleNodeCount() && !loop.pendingLifecycleNodeCount());
        std::printf("cr5 retired owner=%c phase=Shutdown nodes=0 queued=0 timer_callbacks=0 exceptions=0\n", name);
    }

    // Coordinator only, including all cross-thread control calls.
    void stop() {
        waitFor([&] { return running.entered(); });
        for (const auto& control : controls) {
            GW_CHECK(control.tryStop() == PostResult::Accepted && control.tryStop() == PostResult::Accepted);
        }
        std::printf("cr5 stops owner=%c accepted=4\n", name);
    }

    void finish(std::jthread& thread) {
        running.release();
        waitFor([&] { return sealed.entered(); });
        for (const auto& control : controls) {
            GW_CHECK(control.tryConnect() == PostResult::Shutdown && control.tryStop() == PostResult::Shutdown);
        }
        std::printf("cr5 sealed owner=%c quit=2 shutdown=4\n", name);
        sealed.release();
        thread.join();
        for (const auto& control : controls) {
            GW_CHECK(!control.available() && control.tryStop() == PostResult::OwnerUnavailable);
            GW_CHECK(control.tryConnect() == PostResult::OwnerUnavailable);
        }
        std::printf("cr5 joined owner=%c unavailable=4\n", name);
    }
};

void sendEcho(Client& client, const std::string& name) {
    const auto body = "ECHO " + name + "/1";
    client.expect("REPLY " + body);
    client.send(body);
}

net::TcpServerStopFuture retireOriginal(Scenario& first, net::EventLoop& c, Client& alice,
                                       Client& bob, RestartTicket& old) {
    ExitPair pair{'X'};
    std::unique_ptr<Client> work, pending;
    std::jthread thread([&] {
        net::EventLoop loop;
        work = std::make_unique<Client>(loop, first.address, "work", Client::Use::Restart);
        pending = std::make_unique<Client>(loop, first.address, "pending", Client::Use::Restart);
        pair.run(loop);
        GW_CHECK(work->released() && pending->released());
        work.reset();
        pending.reset();
        pair.retired(loop);
    });
    auto& x = *pair.started.get_future().get();
    on(x, [&] { work->start(); });
    waitFor([&] { return on(x, [&] { return work->quiet(1); }); });
    on(c, [&] { sendEcho(alice, "alice"); });
    first.wait("old reply", [](const auto& s) { return s.reserved == 1; });
    on(x, [&] {
        sendEcho(*work, "work");
        pending->start();
    });
    first.wait("in flight and binding", [](const auto& s) {
        return s.reserved == 2 && s.attempt == 4 && s.online == 3 && s.unicasts == 3 &&
               !s.pendingScopes && !s.buffered && !s.queueDepth;
    });
    waitFor([&] { return on(c, [&] { return alice.outstanding(); }); });
    on(c, [&] {
        alice.awaitServerClose();
        bob.awaitServerClose();
    });
    waitFor([&] { return on(x, [&] { return work->outstanding() && pending->outstanding(); }); });
    GW_CHECK(x.executor().post([&] {
        pair.pause(work->control(), pending->control());
        work->cancelForQuit();
        pending->cancelForQuit();
        pair.quit(x);
        work->closeForQuit();
        pending->closeForQuit();
    }) == PostResult::Accepted);
    pair.stop();
    return first.drainRestart(&old, [&] {
        waitFor([&] { return on(c, [&] { return alice.released() && bob.released(); }); });
        pair.finish(thread);
    });
}

thread_local unsigned failures;
thread_local Clock::time_point failedAt;

void diagnostic(const char* message, int length) {
    const std::string_view line(message, static_cast<std::size_t>(length));
    if (line.contains("Connector::handleError SO_ERROR = ") || line.contains("Connector::handleWrite SO_ERROR = ")) {
        failedAt = Clock::now();
        std::printf("cr5 failed attempt=%u thread=%zu\n", ++failures,
                    std::hash<std::thread::id>{}(std::this_thread::get_id()));
    }
    std::fwrite(message, 1, line.size(), stderr);
}

void retireAttempts(const net::InetAddress& address) {
    ExitPair pair{'Y'};
    std::unique_ptr<net::TcpClient> retry, connecting;
    std::jthread thread([&] {
        net::EventLoop loop;
        auto make = [&](const char* name) {
            auto client = std::make_unique<net::TcpClient>(&loop, address, name,
                net::ConnectorOptions{.initRetryDelay = Client::backoff, .maxRetryDelay = Client::backoff,
                                      .connectTimeout = 5s, .enableRetry = true});
            client->setConnectionBackpressureOptions({.lowWaterMarkBytes = 256, .highWaterMarkBytes = 512,
                                                      .hardLimitBytes = 1024, .maxInputBufferBytes = 1024});
            client->setConnectionCallback([](const auto&) { GW_CHECK(false && "unexpected publication"); });
            client->setTerminalConnectFailureCallback([](const auto&, auto) { GW_CHECK(false && "late failure"); });
            return client;
        };
        retry = make("backoff");
        connecting = make("connecting");
        pair.run(loop);
        GW_CHECK(failures == 1 || failures == 2);
        GW_CHECK(!retry->connection() && !connecting->connection());
        retry.reset();
        connecting.reset();
        pair.retired(loop);
    });
    auto& y = *pair.started.get_future().get();
    on(y, [&] { GW_CHECK(retry->tryConnect() == PostResult::Accepted); });
    // Observe the synchronous failure diagnostic only after the connector
    // handler returned. No timer or completion can run inside the next gate.
    waitFor([&] { return on(y, [] { return failures == 1; }); });
    GW_CHECK(y.executor().post([&] {
        GW_CHECK(retry->retry() && !retry->connection() && Clock::now() - failedAt < Client::backoff);
        GW_CHECK(connecting->tryConnect() == PostResult::Accepted && !connecting->connection() && failures == 1);
        pair.pause(retry->control(), connecting->control());
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - failedAt);
        GW_CHECK(elapsed >= 0ms && elapsed < Client::backoff);
        std::printf("cr5 backoff delay_ms=500 elapsed_ms=%lld\n", static_cast<long long>(elapsed.count()));
        pair.quit(y);
    }) == PostResult::Accepted);
    pair.stop();
    pair.finish(thread);
}

void listening(const Scenario& server, unsigned instance) {
    std::printf("cr5 listen instance=%u port=%u\n", instance, static_cast<unsigned>(server.address.port()));
}

}  // namespace

void clientRestart() {
    gamenet::base::Logger::setOutputFunction(diagnostic);
    Scenario first({.tcpClients = true, .instance = 1});
    listening(first, 1);
    net::EventLoopThread clients;
    auto& c = *clients.startLoop();
    std::unique_ptr<Client> alice, bob;
    on(c, [&] {
        alice = std::make_unique<Client>(c, first.address, "alice", Client::Use::Restart);
        bob = std::make_unique<Client>(c, first.address, "bob", Client::Use::Restart);
        alice->start();
    });
    auto received = [&](Client& client, unsigned frames) {
        waitFor([&] { return on(c, [&] { return client.quiet(frames); }); });
    };
    received(*alice, 1);
    on(c, [&] { bob->start(); });
    received(*bob, 1);
    RestartTicket old;
    const auto original = retireOriginal(first, c, *alice, *bob, old);
    retireAttempts(first.address);

    Scenario second({.tcpClients = true, .instance = 2, .port = first.address.port()});
    GW_CHECK(second.address.toIpPort() == first.address.toIpPort());
    listening(second, 2);
    const auto horizon = Clock::now() + 550ms;
    on(c, [&] {
        GW_CHECK(!alice->resume(old.instance) && !bob->resume(2));
        std::printf("cr5 grant instance=2 old=0 bob=0 alice=1\n");
        GW_CHECK(alice->resume(2));
    });
    received(*alice, 1);
    on(c, [&] { sendEcho(*alice, "alice"); });
    second.wait("new reply", [](const auto& s) { return s.reserved == 1 && s.unicasts == 1; });
    second.inspect([&](Gateway& gateway) { gateway.replayRestart(old); });
    received(*alice, 2);
    std::this_thread::sleep_until(horizon);
    GW_CHECK(Clock::now() >= horizon);
    second.onlineBaseline(1, 0);
    std::printf("cr5 horizon ms=550 online=1\n");
    on(c, [&] {
        GW_CHECK(bob->released() && bob->epoch() == 1 && alice->epoch() == 2);
        alice->exchange("PING");
    });
    received(*alice, 3);
    on(c, [&] { alice->disconnect(3); });
    waitFor([&] { return on(c, [&] { return alice->released(); }); });
    on(c, [&] {
        GW_CHECK(!c.callbackExceptionCount() && bob->released());
        alice.reset();
        bob.reset();
        GW_CHECK(!c.attachedLifecycleNodeCount());
    });
    clients.stop();
    std::printf("cr5 released owner=C clients=2 timers=0 weak=0\n");
    second.onlineBaseline(0, 1);
    const auto replacement = second.drainRestart(nullptr);
    gamenet::base::Logger::setOutputFunction({});
    GW_CHECK(&original.get() != &replacement.get() && original.get().initialConnectionCount == 4);
    GW_CHECK(original.get().outcome == net::TcpServerStopOutcome::Drained);
    std::printf("cr5 independent original=4 replacement=0\n");
}

}  // namespace gateway
