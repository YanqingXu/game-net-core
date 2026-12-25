// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Gateway.h"
#include "Peer.h"

#include <gamenet/core/net/EventLoopThread.h>

namespace gateway {
namespace {

template<class Predicate>
void awaitInterruption(const char* stage, Predicate ready) {
    const auto deadline = Clock::now() + 5s;
    while (!ready()) {
        if (Clock::now() >= deadline) {
            std::fprintf(stderr, "interrupted stop timeout at %s\n", stage);
            std::abort();
        }
        std::this_thread::sleep_for(1ms);
    }
}

void verifyInterrupted(const net::TcpServerStopFuture& observer) {
    GW_CHECK(observer.wait_for(0ms) == std::future_status::ready);
    const auto& result = observer.get();
    GW_CHECK(result.outcome == net::TcpServerStopOutcome::ServerDestroyed);
    GW_CHECK(result.initialConnectionCount == 1 && result.forcedConnectionCount == 1);
}

}  // namespace

void interruptedStop() {
    using net::PostResult;
    net::EventLoopThread thread;
    auto& management = *thread.startLoop();
    std::unique_ptr<net::TcpServer> server;
    std::unique_ptr<session::SessionManager> sessions;
    auto global = std::make_shared<net::TcpOutputMemoryBudget>();
    TestGate gate;
    std::weak_ptr<net::TcpConnection> connection;
    std::weak_ptr<transport::TransportEndpoint> endpoint;
    std::promise<net::EventLoopExecutor> bound;
    std::promise<void> returned;
    auto destroyed = returned.get_future();
    std::atomic<unsigned> up{}, down{}, closed{};
    bool joined = false;  // M only
    unsigned retired = 0;

    const auto address = on(management, [&] {
        GW_CHECK(management.attachedLifecycleNodeCount() == 0);
        sessions = std::make_unique<session::SessionManager>(&management);
        server = std::make_unique<net::TcpServer>(
            &management, net::InetAddress(0, true), "interrupted");
        server->setThreadNum(1);
        server->setOutputMemoryOptions({.global = global});
        server->setAdmissionOptions({.unauthenticatedTimeout = 15s});
        server->setCloseInfoCallback([&](const auto& conn, const auto&) {
            conn->getLoop()->assertInLoopThread();
            GW_CHECK(conn->closePhase() == net::TcpConnectionClosePhase::Closed);
            GW_CHECK(conn->pendingOutputBytes() == 0 && ++closed == 1);
        });
        server->setConnectionCallback([&](const net::TcpConnectionPtr& conn) {
            conn->getLoop()->assertInLoopThread();
            GW_CHECK(!management.isInLoopThread());
            if (!conn->connected()) {
                GW_CHECK(++down == 1);
                // This notification cannot execute until the destructor has
                // returned on M. It retains no server or connection reference.
                GW_CHECK(management.executor().post([&] {
                    GW_CHECK(joined && ++retired == 1);
                    GW_CHECK(!sessions->offline({1}) && sessions->size() == 0);
                }) == PostResult::Accepted);
                return;
            }
            GW_CHECK(++up == 1);
            conn->setSendBufferSize(blockBytes);
            auto target = std::make_shared<transport::TcpTransportEndpoint>(
                transport::TransportSessionId{1}, conn);
            GW_CHECK(management.executor().post([&, conn, target] {
                auto auth = sessions->authenticate("alice", target);
                GW_CHECK(auth.status == session::AuthenticateStatus::Created && auth.session);
                GW_CHECK(server->tryMarkConnectionAuthenticated(conn) == PostResult::Accepted);
                connection = conn;
                endpoint = target;
                const auto binding = auth.session->binding();
                const auto owner = target->ownerExecutor();
                GW_CHECK(owner.post([&, target, binding] {
                    GW_CHECK(target->ownerExecutor().isInOwnerThread());
                    GW_CHECK(binding.tracked() && binding.isCurrent());
                    GW_CHECK(target->send(wire("JOINED alice")) == transport::EndpointResult::Accepted);
                }) == PostResult::Accepted);
                bound.set_value(owner);
            }) == PostResult::Accepted);
        });
        server->start();
        return server->listenAddress();
    });

    Peer peer(address, static_cast<int>(blockBytes));
    auto ready = bound.get_future();
    GW_CHECK(ready.wait_for(5s) == std::future_status::ready);
    const auto worker = ready.get();
    peer.expect("JOINED alice");
    const auto binding = on(management, [&] {
        const auto current = sessions->findByTransport({1});
        GW_CHECK(current && current == sessions->findByPlayer("alice"));
        return current->binding();
    });
    // Keep a real accepted frame outstanding. Its undelivered suffix will
    // be discarded by retirement. No waiter on N calls back into M.
    GW_CHECK(worker.post([&] {
        const auto target = endpoint.lock();
        GW_CHECK(target && target->ownerExecutor().isInOwnerThread());
        GW_CHECK(binding.tracked() && binding.isCurrent());
        const auto frame = wire(std::string(bulkBytes, 'x'));
        std::string_view bytes(frame);
        while (!bytes.empty()) {
            const auto chunk = bytes.substr(0, blockBytes);
            GW_CHECK(target->send(chunk) == transport::EndpointResult::Accepted);
            bytes.remove_prefix(chunk.size());
        }
        gate.pause();
    }) == PostResult::Accepted);
    awaitInterruption("network owner paused", [&] { return gate.entered(); });
    const auto held = global->snapshot().pendingBytes;
    GW_CHECK(held > wire("JOINED alice").size() && held <= bulkBytes + 4 + wire("JOINED alice").size());

    const auto observers = on(management, [&] {
        const auto stats = server->outputMemoryStats();
        GW_CHECK(stats.loops.size() == 1 && stats.loops.front().pendingBytes == held);
        GW_CHECK(stats.server.pendingBytes == held && stats.global && stats.global->pendingBytes == held);
        const auto current = connection.lock();
        GW_CHECK(current && current->pendingOutputBytes() == held);
        GW_CHECK(server->connectionCount() == 1 && server->admissionStats().authenticated == 1);
        auto first = server->stopGracefully({30s});
        auto second = server->stopGracefully({0ms});
        GW_CHECK(first.wait_for(0ms) == std::future_status::timeout);
        GW_CHECK(second.wait_for(0ms) == std::future_status::timeout);
        sessions->shutdown();
        GW_CHECK(!binding.isCurrent() && sessions->size() == 0);
        return std::pair{first, second};
    });
    GW_CHECK(management.executor().post([&] {
        server.reset();
        joined = true;
        returned.set_value();
    }) == PostResult::Accepted);
    GW_CHECK(observers.first.wait_for(5s) == std::future_status::ready);
    verifyInterrupted(observers.first);
    verifyInterrupted(observers.second);
    GW_CHECK(&observers.first.get() == &observers.second.get());
    // Quit seals admission before joining. Only the coordinator releases N.
    awaitInterruption("worker admission sealed", [&] { return !worker.available(); });
    GW_CHECK(worker.post([] {}) == PostResult::Shutdown);
    GW_CHECK(destroyed.wait_for(0ms) == std::future_status::timeout);
    GW_CHECK(!connection.expired() && down == 0 && closed == 0);
    GW_CHECK(global->snapshot().pendingBytes == held);
    std::printf("GW4 interrupted ServerDestroyed initial=1 forced=1 returned=0 pending=%zu\n", held);
    gate.release();
    GW_CHECK(destroyed.wait_for(5s) == std::future_status::ready);
    GW_CHECK(worker.post([] {}) == PostResult::OwnerUnavailable);
    peer.close();
    on(management, [&] {
        GW_CHECK(joined && up == 1 && down == 1 && closed == 1 && retired == 1);
        GW_CHECK(connection.expired() && endpoint.expired());
        GW_CHECK(!sessions->findByPlayer("alice") && !sessions->findByTransport({1}));
        sessions.reset();
        GW_CHECK(global->snapshot().pendingBytes == 0 && global->snapshot().rejectedReservations == 0);
    });
    // Allow base IOCP cancellation completions to retire after destruction.
    awaitInterruption("base cleanup", [&] {
        return on(management, [&] {
            GW_CHECK(management.callbackExceptionCount() == 0);
            return !management.attachedLifecycleNodeCount() && !management.pendingLifecycleNodeCount();
        });
    });
    thread.stop();
    verifyInterrupted(observers.first);
    verifyInterrupted(observers.second);
    std::printf("GW4 interrupted returned=1 worker=OwnerUnavailable down=1 closed=1 "
                "retired=1 base=0 pending=0 remaining=0\n");
}

}  // namespace gateway
