// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Gateway.h"
#include "Peer.h"

#include <gamenet/core/net/Buffer.h>
#include <gamenet/core/net/EventLoopThread.h>

#include <any>
#include <set>

namespace gateway {
namespace {
using gamenet::DispatchResult;
using net::PostResult;
using transport::CloseReason;

enum class Handoff { Input, Output, Reply };

const char* direction(Handoff handoff) {
    switch (handoff) {
    case Handoff::Input: return "N->M";
    case Handoff::Output: return "L->M";
    case Handoff::Reply: return "M->N";
    }
    std::abort();
}

// The first peer exercises one real admission failure. The other owns a
// separate network loop and completes a full request after recovery.
class HandoffCase {
    struct Stream {
        Endpoint endpoint;
        gamenet::protocol::PacketFramer decoder;
    };

public:
    HandoffCase(Handoff handoff, net::EventLoop& management, net::EventLoop& logic)
        : handoff_(handoff), management_(management), logicOwner_(logic),
          sessions_(&management), server_(&management, net::InetAddress(0, true), "handoff") {
        management_.assertInLoopThread();
    }

    void startLogic() {
        logicOwner_.assertInLoopThread();
        logic_ = std::make_unique<game::LogicLoop>(&logicOwner_, game::LogicLoopOptions{.tickInterval = 2ms});
        logic_->setHandler([this](game::GameCommand command) {
            logicOwner_.assertInLoopThread();
            GW_CHECK(command.binding.tracked() && command.binding.isCurrent());
            GW_CHECK(handled_.insert(command.transportId.value).second);
            command.payload = "REPLY " + command.payload;
            return std::optional{std::move(command)};
        });
        logic_->setOutputCallback([this](game::GameCommand command) {
            logicOwner_.assertInLoopThread();
            const auto id = command.transportId.value;
            const auto result = management_.executor().post([this, command = std::move(command)] {
                management_.assertInLoopThread();
                const auto current = sessions_.findByTransport(command.transportId);
                GW_CHECK(current && command.binding.isCurrent());
                GW_CHECK(current->binding().generation() == command.binding.generation());
                reply(current->endpoint(), command.binding, command.payload, command.requestId);
            });
            if (result != PostResult::Accepted) {
                GW_CHECK(result == PostResult::QueueFull && id == 1);
                reject(Handoff::Output, firstEndpoint_.lock());
            }
        });
        logic_->start();
    }

    net::InetAddress start() {
        management_.assertInLoopThread();
        server_.setThreadNum(2);
        server_.setAdmissionOptions({.unauthenticatedTimeout = 15s});
        server_.setConnectionCallback([this](const auto& conn) {
            conn->getLoop()->assertInLoopThread();
            if (conn->connected()) {
                GW_CHECK(!management_.isInLoopThread() && !logicOwner_.isInLoopThread());
                auto stream = std::make_shared<Stream>();
                stream->endpoint = std::make_shared<transport::TcpTransportEndpoint>(
                    transport::TransportSessionId{nextId_++}, conn);
                conn->setContext(stream);
            } else {
                disconnected(conn);
            }
        });
        server_.setMessageCallback([this](const auto& conn, net::Buffer* input) {
            conn->getLoop()->assertInLoopThread();
            auto stream = std::any_cast<std::shared_ptr<Stream>>(conn->getContext());
            auto decoded = stream->decoder.push(input->retrieveAllAsString());
            if (decoded.status == gamenet::protocol::FrameStatus::NeedMoreData) return;
            GW_CHECK(decoded.status == gamenet::protocol::FrameStatus::FramesReady);
            GW_CHECK(decoded.frames.size() == 1);
            receive(conn, stream->endpoint, std::move(decoded.frames.front()));
        });
        // Even the disconnect notification can lose ordinary admission.
        // One bounded slot suffices for this single failing transport. The
        // periodic management pass consumes it independently of user posts.
        reconcile_ = management_.runEvery(2ms, [this] {
            const Id id = missedOffline_.exchange(0);
            if (!id) return;
            const auto current = sessions_.findByTransport({id});
            GW_CHECK(current && !current->endpoint()->isOpen());
            GW_CHECK(sessions_.offline({id}) && !current->binding().isCurrent());
            GW_CHECK(++reconciled_ == 1);
        });
        server_.start();
        return server_.listenAddress();
    }

    void exercise(Peer& first, Peer& healthy) {
        if (handoff_ == Handoff::Input) {
            GW_CHECK(management_.executor().post([this] {
                fill(management_);
                pause(management_);
            }) == PostResult::Accepted);
            wait("management full", [&] { return gate_.entered(); });
        }
        first.write(wire("reject"));
        wait("overload close", [&] {
            return gate_.entered() && closed_ && (handoff_ == Handoff::Reply || missedOffline_ == 1);
        });
        gate_.release();
        first.finish(true);
        wait("accepted tasks drained", [&] { return drained_.load(); });
        wait("first retired", [&] {
            return on(management_, [&] {
                return server_.connectionCount() == 1 && sessions_.size() == 1 &&
                       !sessions_.findByTransport({1}) && !sessions_.findByPlayer("alice");
            });
        });
        healthy.exchange("healthy");
        on(management_, [&] {
            const auto bob = sessions_.findByTransport({2});
            GW_CHECK(bob && bob == sessions_.findByPlayer("bob"));
            GW_CHECK(bob->endpoint()->requestClose(CloseReason::Normal) == DispatchResult::Accepted);
        });
        healthy.finish();
        wait("healthy retired", [&] {
            return on(management_, [&] {
                return server_.connectionCount() == 0 && sessions_.size() == 0;
            });
        });
    }

    net::TcpServerStopFuture stop() {
        management_.assertInLoopThread();
        GW_CHECK(management_.tryCancel(reconcile_) == PostResult::Accepted);
        sessions_.shutdown();
        return server_.stopGracefully({5s});
    }

    void retireLogic() {
        logicOwner_.assertInLoopThread();
        auto dropped = logic_->stop();
        const auto queue = logic_->queueSnapshot();
        GW_CHECK(!dropped.droppedCommands && !dropped.droppedBytes);
        GW_CHECK(!queue.accepting && queue.depth == 0 && queue.queuedBytes == 0);
        GW_CHECK(handled_.contains(2) && handled_.contains(1) == (handoff_ != Handoff::Input));
        GW_CHECK(queue.accepted == handled_.size());
        GW_CHECK(logicOwner_.callbackExceptionCount() == 0);
        logic_.reset();
    }

    void verify() const {
        management_.assertInLoopThread();
        GW_CHECK(management_.callbackExceptionCount() == 0);
        GW_CHECK(joins_.size() == 2 && owners_.size() == 2 && sent_ == 3);
        GW_CHECK(heartbeats_.contains(2) && heartbeats_.contains(1) == (handoff_ != Handoff::Input));
        GW_CHECK(offlines_.contains(2) && offlines_.contains(1) == (handoff_ == Handoff::Reply));
        GW_CHECK(reconciled_ + offlines_.size() == 2 && !missedOffline_);
        GW_CHECK(!sessions_.size() && !server_.connectionCount());
        for (const auto id : joins_) GW_CHECK(!sessions_.findByTransport({id}));
        GW_CHECK(!sessions_.findByPlayer("alice") && !sessions_.findByPlayer("bob"));
        const auto stats = server_.admissionStats();
        GW_CHECK(stats.accepted == 2 && stats.authenticated == 2 && stats.activeConnections == 0);
        for (const auto& conn : connections_) GW_CHECK(conn.expired());
        for (const auto& endpoint : endpoints_) GW_CHECK(endpoint.expired());
        const auto memory = server_.outputMemoryStats();
        GW_CHECK(memory.server.pendingBytes == 0);
        for (const auto& loop : memory.loops) GW_CHECK(loop.pendingBytes == 0);
        std::printf("handoff=%s forced=1 authCallbacks=%zu heartbeatCallbacks=%zu "
                    "offlineCallbacks=%zu reconciled=%zu Drained remaining=0\n",
                    direction(handoff_), joins_.size(), heartbeats_.size(), offlines_.size(), reconciled_);
    }

private:
    template<class Predicate>
    void wait(const char* stage, Predicate ready) {
        const auto deadline = Clock::now() + 5s;
        while (!ready()) {
            if (Clock::now() >= deadline) {
                std::fprintf(stderr, "timeout %s at %s gate=%d close=%d pendingOffline=%llu drained=%d\n",
                             direction(handoff_), stage, gate_.entered(), closed_.load(),
                             static_cast<unsigned long long>(missedOffline_.load()), drained_.load());
                std::abort();
            }
            std::this_thread::sleep_for(1ms);
        }
    }

    // Only the queue's own thread fills it. Its last accepted item is an
    // independent progress witness after the external coordinator resumes it.
    void fill(net::EventLoop& loop) {
        loop.assertInLoopThread();
        const auto limit = net::EventLoopOptions{}.maxPendingFunctors;
        const auto executor = loop.executor();
        for (auto i = loop.pendingFunctorCount(); i + 1 < limit; ++i) {
            GW_CHECK(executor.post([] {}) == PostResult::Accepted);
        }
        GW_CHECK(executor.post([this] { drained_ = true; }) == PostResult::Accepted);
        GW_CHECK(loop.pendingFunctorCount() == limit && loop.rejectedFunctorCount() == 0);
    }

    void pause(net::EventLoop& loop) {
        gate_.pause();
        // With M full, the subsequent postOffline is refused as well.
        GW_CHECK(loop.rejectedFunctorCount() == (handoff_ == Handoff::Reply ? 1U : 2U));
    }

    void reject(Handoff stage, const Endpoint& endpoint) {
        GW_CHECK(stage == handoff_ && endpoint && endpoint->id().value == 1);
        GW_CHECK(endpoint->requestClose(CloseReason::Overloaded) == DispatchResult::Accepted);
        GW_CHECK(!closed_.exchange(true));
        std::printf("handoff=%s transport=1 request=1 QueueFull requestClose=Accepted\n", direction(stage));
    }

    void receive(const net::TcpConnectionPtr& conn, const Endpoint& endpoint, std::string frame) {
        const auto id = endpoint->id().value;
        if (frame.starts_with("JOIN ")) {
            GW_CHECK(frame == (id == 1 ? "JOIN alice" : "JOIN bob"));
            const auto posted = sessions_.postAuthenticate(frame.substr(5), endpoint,
                [this, id, weak = std::weak_ptr(conn)](session::AuthenticateResult auth) {
                    management_.assertInLoopThread();
                    GW_CHECK(auth.dispatch == DispatchResult::Accepted && auth.session);
                    GW_CHECK(auth.status == session::AuthenticateStatus::Created);
                    GW_CHECK(joins_.insert(id).second && auth.session->transportId().value == id);
                    auto endpoint = auth.session->endpoint();
                    GW_CHECK(owners_.insert(endpoint->ownerExecutor().id()).second);
                    if (id == 1) firstEndpoint_ = endpoint;
                    endpoints_.push_back(endpoint);
                    connections_.push_back(weak);
                    GW_CHECK(server_.tryMarkConnectionAuthenticated(weak.lock()) == PostResult::Accepted);
                    reply(endpoint, auth.session->binding(), "JOINED " + auth.session->playerId(), 0);
                });
            GW_CHECK(posted == DispatchResult::Accepted);
            return;
        }
        GW_CHECK(frame == (id == 1 ? "reject" : "healthy"));
        const bool blockReply = id == 1 && handoff_ == Handoff::Reply;
        if (blockReply) fill(*conn->getLoop());
        // The heartbeat and owned payload share a single N -> M admission.
        const auto posted = sessions_.postHeartbeat({id},
            [this, id, payload = std::move(frame)](DispatchResult terminal) mutable {
                management_.assertInLoopThread();
                GW_CHECK(terminal == DispatchResult::Accepted && heartbeats_.insert(id).second);
                const auto current = sessions_.findByTransport({id});
                GW_CHECK(current && current->binding().isCurrent());
                const bool blockOutput = id == 1 && handoff_ == Handoff::Output;
                if (blockOutput) fill(management_);
                game::GameCommand command;
                command.sessionId = current->sessionId();
                command.transportId = current->transportId();
                command.binding = current->binding();
                command.requestId = id;
                command.payload = std::move(payload);
                GW_CHECK(logic_->submit(std::move(command)) == game::SubmitResult::Accepted);
                if (blockOutput) pause(management_);
            });
        if (posted != DispatchResult::Accepted) {
            GW_CHECK(posted == DispatchResult::QueueFull && id == 1);
            reject(Handoff::Input, endpoint);
            return;  // requestClose can re-enter the disconnect callback.
        }
        if (blockReply) pause(*conn->getLoop());
    }

    void reply(const Endpoint& endpoint, session::SessionBinding binding,
               const std::string& payload, Id request) {
        management_.assertInLoopThread();
        auto encoded = encoder_.encode(payload);
        GW_CHECK(encoded && binding.transportId() == endpoint->id());
        const auto posted = endpoint->ownerExecutor().post(
            [this, endpoint, binding, frame = std::move(*encoded)] {
                GW_CHECK(endpoint->ownerExecutor().isInOwnerThread());
                GW_CHECK(binding.tracked() && binding.isCurrent());
                GW_CHECK(endpoint->send(frame) == transport::EndpointResult::Accepted);
                ++sent_;
            });
        if (posted != PostResult::Accepted) {
            GW_CHECK(posted == PostResult::QueueFull && request == 1);
            reject(Handoff::Reply, endpoint);
        }
    }

    void disconnected(const net::TcpConnectionPtr& conn) {
        auto stream = std::any_cast<std::shared_ptr<Stream>>(conn->getContext());
        const Id id = stream->endpoint->id().value;
        const auto close = conn->closeInfo();
        GW_CHECK(close && close->reason == (id == 1 ? net::TcpConnectionCloseReason::ForcedShutdown
                                                    : net::TcpConnectionCloseReason::GracefulShutdown));
        const auto posted = sessions_.postOffline({id}, [this, id](DispatchResult terminal) {
            management_.assertInLoopThread();
            GW_CHECK(terminal == DispatchResult::Accepted && offlines_.insert(id).second);
            GW_CHECK(!sessions_.findByTransport({id}));
        });
        if (posted != DispatchResult::Accepted) {
            GW_CHECK(posted == DispatchResult::QueueFull && id == 1 && handoff_ != Handoff::Reply);
            GW_CHECK(missedOffline_.exchange(id) == 0);
        }
    }

    const Handoff handoff_;
    net::EventLoop& management_;
    net::EventLoop& logicOwner_;
    TestGate gate_;
    std::atomic<bool> closed_{false}, drained_{false};
    std::atomic<Id> nextId_{1}, missedOffline_{0};
    std::atomic<unsigned> sent_{0};
    std::unique_ptr<game::LogicLoop> logic_;
    std::set<Id> handled_;  // L only
    // Published by M before submit. L may only lock the weak endpoint to
    // request terminal close if posting its output to M fails.
    std::weak_ptr<transport::TransportEndpoint> firstEndpoint_;
    std::set<Id> joins_, heartbeats_, offlines_, owners_;
    std::vector<std::weak_ptr<net::TcpConnection>> connections_;
    std::vector<std::weak_ptr<transport::TransportEndpoint>> endpoints_;
    std::size_t reconciled_{};
    net::TimerId reconcile_;
    gamenet::protocol::PacketFramer encoder_;
    session::SessionManager sessions_;
    net::TcpServer server_;
};

void runHandoff(Handoff handoff) {
    net::EventLoopThread managementThread, logicThread;
    auto& management = *managementThread.startLoop();
    auto& logic = *logicThread.startLoop();
    auto test = on(management, [&] { return std::make_unique<HandoffCase>(handoff, management, logic); });
    on(logic, [&] { test->startLogic(); });
    const auto address = on(management, [&] { return test->start(); });
    Peer first(address);
    first.write(wire("JOIN alice"));
    first.expect("JOINED alice");
    Peer healthy(address);
    healthy.write(wire("JOIN bob"));
    healthy.expect("JOINED bob");
    test->exercise(first, healthy);
    auto done = on(management, [&] { return test->stop(); });
    on(logic, [&] { test->retireLogic(); });
    GW_CHECK(done.wait_for(5s) == std::future_status::ready);
    GW_CHECK(done.get().outcome == net::TcpServerStopOutcome::Drained);
    GW_CHECK(done.get().initialConnectionCount == 0 && done.get().forcedConnectionCount == 0);
    on(management, [&] {
        test->verify();
        test.reset();
    });
    logicThread.stop();
    managementThread.stop();
}

}  // namespace

void handoffPressure() {
    for (auto handoff : {Handoff::Input, Handoff::Output, Handoff::Reply}) runHandoff(handoff);
}

}  // namespace gateway
