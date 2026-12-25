// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Gateway.h"
#include "Peer.h"

#include <gamenet/core/net/EventLoopThread.h>

namespace gateway {

void forcedStop(bool upgrade) {
    using Outcome = net::TcpServerStopOutcome;
    constexpr auto deadline = 1s;
    const auto expected = upgrade ? Outcome::ForcedByImmediateStop : Outcome::ForcedAfterTimeout;
    const auto label = upgrade ? "ForcedByImmediateStop" : "ForcedAfterTimeout";

    net::EventLoopThread thread;
    auto& management = *thread.startLoop();
    std::unique_ptr<net::TcpServer> server;
    std::unique_ptr<session::SessionManager> sessions;
    auto global = std::make_shared<net::TcpOutputMemoryBudget>();
    std::weak_ptr<net::TcpConnection> connection;
    std::weak_ptr<transport::TransportEndpoint> endpoint;
    std::promise<void> workerExit, controlTimer;
    auto exited = workerExit.get_future();
    auto control = controlTimer.get_future();
    std::size_t timers = 0;  // M only
    std::size_t connected = 0, disconnected = 0, closeInfos = 0;  // N until join
    const auto address = on(management, [&] {
        server = std::make_unique<net::TcpServer>(&management, net::InetAddress(0, true), "forced");
        sessions = std::make_unique<session::SessionManager>(&management);
        server->setThreadNum(1);
        server->setThreadInitCallback([&](net::EventLoop* worker) {
            worker->assertInLoopThread();
            GW_CHECK(!management.isInLoopThread());
            workerExit.set_value_at_thread_exit();
        });
        server->setOutputMemoryOptions({.global = global});
        // Keep the authentication driver outside the drain timer observation window.
        server->setAdmissionOptions({.unauthenticatedTimeout = 15s, .authenticationDeadlineResolution = 10s});
        server->setConnectionCallback([&](const net::TcpConnectionPtr& conn) {
            conn->getLoop()->assertInLoopThread();
            GW_CHECK(!management.isInLoopThread());
            if (!conn->connected()) {
                GW_CHECK(++disconnected == 1 && connected == 1);
                GW_CHECK(conn->closePhase() == net::TcpConnectionClosePhase::Closed);
                GW_CHECK(conn->pendingOutputBytes() == 0);
                return;
            }
            GW_CHECK(++connected == 1);
            auto target = std::make_shared<transport::TcpTransportEndpoint>(
                transport::TransportSessionId{1}, conn);
            GW_CHECK(management.executor().post([&, target, weak = std::weak_ptr(conn)] {
                management.assertInLoopThread();
                auto result = sessions->authenticate("alice", target);
                GW_CHECK(result.status == session::AuthenticateStatus::Created && result.session);
                GW_CHECK(result.dispatch == gamenet::DispatchResult::Accepted);
                GW_CHECK(server->tryMarkConnectionAuthenticated(weak.lock()) == net::PostResult::Accepted);
                connection = weak;
                endpoint = target;
                const auto binding = result.session->binding();
                GW_CHECK(target->ownerExecutor().post([target, binding] {
                    GW_CHECK(target->ownerExecutor().isInOwnerThread());
                    GW_CHECK(binding.tracked() && binding.isCurrent());
                    GW_CHECK(target->send(wire("JOINED alice")) == transport::EndpointResult::Accepted);
                }) == net::PostResult::Accepted);
            }) == net::PostResult::Accepted);
        });
        server->setCloseInfoCallback([&](const auto& conn, const auto& info) {
            conn->getLoop()->assertInLoopThread();
            // The connection keeps its first close reason. The server result
            // records which path eventually forced the uncooperative peer.
            GW_CHECK(info.reason == net::TcpConnectionCloseReason::GracefulShutdown);
            GW_CHECK(conn->closeInfo() == info && ++closeInfos == 1);
        });
        server->start();
        return server->listenAddress();
    });

    Peer peer(address);
    peer.expect("JOINED alice");
    Clock::time_point started;
    auto first = on(management, [&] {
        const auto player = sessions->findByPlayer("alice");
        GW_CHECK(player && player == sessions->findByTransport({1}));
        const auto binding = player->binding();
        GW_CHECK(binding.isCurrent() && sessions->offline({1}) && !binding.isCurrent());
        // No endpoint left for SessionManager::shutdown to close. The FIN
        // below must be driven by the server's own graceful stop.
        sessions->shutdown();
        GW_CHECK(server->connectionCount() == 1 && server->admissionStats().activeConnections == 1);
        management.setEventLoopMetricCallback([&](const net::EventLoopMetricSample& sample) {
            if (sample.event == net::EventLoopMetricEvent::TimersDrained) timers += sample.drainedWork;
        });
        started = Clock::now();
        auto result = server->stopGracefully({deadline});
        GW_CHECK(result.wait_for(0ms) == std::future_status::timeout);
        GW_CHECK(management.runAfter(deadline + 30ms, [&] { controlTimer.set_value(); }).valid());
        return result;
    });
    // An observer supplying zero must not shorten the original deadline.
    auto second = server->stopGracefully({0ms});
    peer.expectEof();
    GW_CHECK(second.wait_for(0ms) == std::future_status::timeout);
    std::printf("server FIN observed peer-open=1 pending=1 upgrade=%d\n", upgrade);
    if (upgrade) {
        server->stop();
        server->stop();
    }
    GW_CHECK(first.wait_for(5s) == std::future_status::ready);
    GW_CHECK(exited.wait_for(0ms) == std::future_status::ready);
    GW_CHECK(second.wait_for(0ms) == std::future_status::ready);
    if (!upgrade) GW_CHECK(Clock::now() >= started + deadline);
    peer.close();
    // Keep M and the server alive across the original deadline. Count the
    // unrelated control timer and, only for a real timeout, the drain timer.
    GW_CHECK(control.wait_for(5s) == std::future_status::ready);
    auto late = on(management, [&] {
        management.setEventLoopMetricCallback({});
        GW_CHECK(timers == (upgrade ? 1U : 2U));
        GW_CHECK(disconnected == 1 && closeInfos == 1 && connection.expired() && endpoint.expired());
        GW_CHECK(sessions->size() == 0 && !sessions->findByPlayer("alice") && !sessions->findByTransport({1}));
        const auto stats = server->admissionStats();
        GW_CHECK(stats.accepted == 1 && stats.authenticated == 1 && stats.authenticationTimedOut == 0);
        GW_CHECK(stats.activeConnections == 0 && server->connectionCount() == 0);
        const auto memory = server->outputMemoryStats();
        GW_CHECK(memory.loops.size() == 1 && memory.loops.front().pendingBytes == 0);
        GW_CHECK(memory.server.pendingBytes == 0 && memory.global && memory.global->pendingBytes == 0);
        auto result = server->stopGracefully();
        GW_CHECK(result.wait_for(0ms) == std::future_status::ready);
        sessions.reset();
        server.reset();
        GW_CHECK(management.attachedLifecycleNodeCount() == 0 && management.callbackExceptionCount() == 0);
        return result;
    });
    thread.stop();
    GW_CHECK(global->snapshot().peakPendingBytes > 0 && global->snapshot().pendingBytes == 0);
    for (const auto& observer : {first, second, late}) {
        const auto& result = observer.get();
        GW_CHECK(&result == &first.get() && result.outcome == expected);
        GW_CHECK(result.initialConnectionCount == 1 && result.forcedConnectionCount == 1);
    }
    std::printf("outcome=%s initial=1 forced=1 observers=3 disconnected=1 closeInfo=1 "
                "workerExit=1 timers=%zu remaining=0\n", label, timers);
}

}  // namespace gateway
