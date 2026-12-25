// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Gateway.h"
#include "Peer.h"

#include <gamenet/core/net/Buffer.h>
#include <gamenet/core/net/EventLoopThread.h>

#include <any>
#include <array>

namespace gateway {
namespace {

using gamenet::DispatchResult;
using net::PostResult;
using Reason = broadcast::BroadcastReason;
using Event = broadcast::BroadcastMetricEvent;
constexpr std::array<std::string_view, 3> requests{"stop", "batch", "backlog"};
constexpr std::string_view cast = "CAST pending";
constexpr auto castBytes = sizeof(std::uint32_t) + cast.size();

// M owns the fixture. Only the external coordinator waits on stages and
// releases gates. The server and logic both outlive their callback stacks.
class PendingCase {
public:
    PendingCase(net::EventLoop& management, net::EventLoop& logic)
        : management_(management), logicOwner_(logic), sessions_(&management),
          dispatcher_({}, [this](const auto& metric) { record(metric); }),
          server_(&management, net::InetAddress(0, true), "pending") {
        management_.assertInLoopThread();
    }

    void startLogic() {
        logicOwner_.assertInLoopThread();
        logic_ = std::make_unique<game::LogicLoop>(
            &logicOwner_, game::LogicLoopOptions{.tickInterval = 2ms, .maxCommandsPerTick = 2});
        logic_->setHandler([this](game::GameCommand command) {
            logicOwner_.assertInLoopThread();
            GW_CHECK(command.binding.tracked() && command.binding.isCurrent());
            GW_CHECK(handled_ < 2 && command.requestId == handled_ + 1);
            GW_CHECK(command.payload == requests[handled_]);
            if (++handled_ == 1) stopFromHandler(command);
            return std::optional{std::move(command)};
        });
        logic_->setOutputCallback([this](game::GameCommand output) {
            logicOwner_.assertInLoopThread();
            // Both callbacks still run for the committed batch. Admission
            // must already be closed even though the token is still current.
            GW_CHECK(!accepting_ && output.binding.isCurrent());
            GW_CHECK(output.requestId == ++suppressed_ && suppressed_ == handled_);
        });
        logic_->setMetricCallback([this](const game::LogicTickMetric& tick) {
            logicOwner_.assertInLoopThread();
            if (!tick.drained) return;
            GW_CHECK(++ticks_ == 1 && tick.drained == 2 && tick.produced == 2);
            GW_CHECK(!tick.queue.accepting && tick.queue.depth == 0 && tick.queue.queuedBytes == 0);
            GW_CHECK(tick.queue.droppedOnStop == 1 && tick.queue.droppedBytesOnStop == requests[2].size());
            GW_CHECK(management_.executor().post([this] { retireSessions(); }) == PostResult::Accepted);
        });
        logic_->start();
        GW_CHECK(logicOwner_.executor().post([this] { beforeTick_.pause(); }) == PostResult::Accepted);
    }

    net::InetAddress start() {
        management_.assertInLoopThread();
        server_.setThreadNum(2);
        server_.setAdmissionOptions({.unauthenticatedTimeout = 15s});
        server_.setConnectionCallback([this](const auto& conn) {
            conn->getLoop()->assertInLoopThread();
            GW_CHECK(!management_.isInLoopThread() && !logicOwner_.isInLoopThread());
            if (!conn->connected()) {
                GW_CHECK(!accepting_);
                ++disconnected_;
                return;
            }
            const auto index = connected_++;
            GW_CHECK(index < 2);
            auto endpoint = std::make_shared<transport::TcpTransportEndpoint>(
                transport::TransportSessionId{index + 1}, conn);
            conn->setContext(std::make_shared<gamenet::protocol::PacketFramer>());
            GW_CHECK(management_.executor().post([this, index, conn, endpoint] {
                auto result = sessions_.authenticate(std::to_string(index), endpoint);
                GW_CHECK(result.status == session::AuthenticateStatus::Created && result.session);
                GW_CHECK(server_.tryMarkConnectionAuthenticated(conn) == PostResult::Accepted);
                owners_[index] = endpoint->ownerExecutor();
                connections_[index] = conn;
                endpoints_[index] = endpoint;
                joined_[index].set_value();
            }) == PostResult::Accepted);
        });
        server_.setMessageCallback([this](const auto& conn, net::Buffer* buffer) {
            conn->getLoop()->assertInLoopThread();
            GW_CHECK(owners_[1].isInOwnerThread());
            auto decoder = std::any_cast<std::shared_ptr<gamenet::protocol::PacketFramer>>(conn->getContext());
            auto result = decoder->push(buffer->retrieveAllAsString());
            GW_CHECK(result.status == gamenet::protocol::FrameStatus::FramesReady ||
                     result.status == gamenet::protocol::FrameStatus::NeedMoreData);
            for (auto& frame : result.frames) {
                GW_CHECK(management_.executor().post([this, payload = std::move(frame)] {
                    admit(payload);
                }) == PostResult::Accepted);
            }
        });
        server_.start();
        return server_.listenAddress();
    }

    void exercise(const net::InetAddress& address) {
        Peer held(address);
        GW_CHECK(joined_[0].get_future().wait_for(5s) == std::future_status::ready);
        Peer sender(address);
        GW_CHECK(joined_[1].get_future().wait_for(5s) == std::future_status::ready);
        GW_CHECK(owners_[0].id() != owners_[1].id());
        GW_CHECK(owners_[0].post([this] { beforeSend_.pause(); }) == PostResult::Accepted);
        const auto deadline = Clock::now() + 5s;
        while (!beforeTick_.entered() || !beforeSend_.entered()) {
            GW_CHECK(Clock::now() < deadline);
            std::this_thread::sleep_for(1ms);
        }
        on(management_, [this] { broadcastToBoth(); });
        sender.expect(cast);
        // Peer receipt can precede the release in the dispatcher task.
        const auto sentDeadline = Clock::now() + 5s;
        while (progress_->snapshot().outstandingTasks != 1) {
            GW_CHECK(Clock::now() < sentDeadline);
            std::this_thread::sleep_for(1ms);
        }
        sender.write(wire(requests[0]) + wire(requests[1]) + wire(requests[2]));
        GW_CHECK(filled_.get_future().wait_for(5s) == std::future_status::ready);
        beforeTick_.release();
        GW_CHECK(revoked_.get_future().wait_for(5s) == std::future_status::ready);
        on(logicOwner_, [this] {
            GW_CHECK(ticks_ == 1 && handled_ == 2 && suppressed_ == 2);
            const auto q = logic_->queueSnapshot();
            GW_CHECK(q.accepted == 3 && q.rejectedStopped == 1 && q.droppedStale == 0);
            GW_CHECK(!q.accepting && q.depth == 0 && q.queuedBytes == 0);
            GW_CHECK(logicOwner_.callbackExceptionCount() == 0);
            logic_.reset();
            std::printf("pending committed=2 handled=2 suppressed=2 queuedDrops=1 droppedBytes=%zu "
                        "rejectedStopped=1 depth=0 bytes=0\n", q.droppedBytesOnStop);
        });
        checkPending();
        GW_CHECK(stopped_.wait_for(0s) == std::future_status::timeout);
        beforeSend_.release();
        held.finish();
        sender.finish();
        GW_CHECK(stopped_.wait_for(7s) == std::future_status::ready);
        GW_CHECK(repeated_.wait_for(0s) == std::future_status::ready);
        GW_CHECK(&stopped_.get() == &repeated_.get());
        GW_CHECK(stopped_.get().outcome == net::TcpServerStopOutcome::Drained);
        GW_CHECK(stopped_.get().initialConnectionCount == 2 && stopped_.get().forcedConnectionCount == 0);
    }

    void verify() const {
        management_.assertInLoopThread();
        GW_CHECK(management_.callbackExceptionCount() == 0 && !logic_);
        GW_CHECK(sessions_.size() == 0 && server_.connectionCount() == 0);
        GW_CHECK(disconnected_ == 2 && terminal_ == 1);
        const auto stats = server_.admissionStats();
        GW_CHECK(stats.accepted == 2 && stats.authenticated == 2 && stats.activeConnections == 0);
        GW_CHECK(stats.authenticationTimedOut == 0);
        const auto memory = server_.outputMemoryStats();
        GW_CHECK(memory.server.pendingBytes == 0 && memory.loops.size() == 2);
        for (const auto& loop : memory.loops) GW_CHECK(loop.pendingBytes == 0);
        const auto p = progress_->snapshot();
        GW_CHECK(p.complete && p.scheduledEndpoints == 2 && p.acceptedEndpoints == 1);
        GW_CHECK(p.droppedEndpoints == 1 && p.reasonCount(Reason::OfflineSession) == 1);
        GW_CHECK(p.outstandingTasks == 0 && p.outstandingBytes == 0);
        const auto budgets = dispatcher_.outstandingStats();
        GW_CHECK(!budgets.global.accepting && budgets.global.tasks == 0 && budgets.global.bytes == 0);
        GW_CHECK(budgets.owners.size() == 2);
        for (const auto& owner : budgets.owners) GW_CHECK(owner.tasks == 0 && owner.bytes == 0);
        for (std::size_t i = 0; i < 2; ++i) {
            GW_CHECK(!sessions_.findByPlayer(std::to_string(i)) && !sessions_.findByTransport({i + 1}));
            GW_CHECK(connections_[i].expired() && endpoints_[i].expired() && !owners_[i].available());
            GW_CHECK(metrics_[i] == 2);
        }
        std::printf("pending scheduled=2 sent=1 offline=1 tasks=0 bytes=0 sessionShutdown=1 "
                    "Drained remaining=0\n");
    }

private:
    void admit(const std::string& payload) {
        management_.assertInLoopThread();
        GW_CHECK(accepting_ && submitted_ < requests.size() && payload == requests[submitted_]);
        const auto current = sessions_.findByTransport({2});
        GW_CHECK(current && current->binding().tracked() && current->binding().isCurrent());
        game::GameCommand command;
        command.requestId = ++submitted_;
        command.sessionId = current->sessionId();
        command.transportId = current->transportId();
        command.binding = current->binding();
        command.payload = payload;
        GW_CHECK(logic_->submit(std::move(command)) == game::SubmitResult::Accepted);
        if (submitted_ == requests.size()) {
            GW_CHECK(logic_->queueSnapshot().depth == 3);
            filled_.set_value();
        }
    }

    void broadcastToBoth() {
        management_.assertInLoopThread();
        broadcast::BroadcastRouter router(&management_);
        std::vector<broadcast::BroadcastTarget> targets;
        for (Id id : {1, 2}) {
            const auto current = sessions_.findByTransport({id});
            GW_CHECK(current && current->binding().tracked());
            targets.emplace_back(current->endpoint(), current->binding());
        }
        auto plan = router.route(std::make_shared<const std::string>(wire(cast)), targets);
        GW_CHECK(plan.accepted() == 2 && plan.batchCount() == 2 && plan.dropped() == 0);
        auto result = dispatcher_.dispatch(std::move(plan));
        GW_CHECK(result.progress && result.scheduledTasks == 2 && result.droppedEndpoints == 0);
        progress_ = std::move(result.progress);
    }

    void record(const broadcast::BroadcastMetric& metric) {
        const auto i = metric.transportId.value - 1;
        GW_CHECK(i < 2 && owners_[i].isInOwnerThread() && metric.payloadBytes == castBytes);
        auto& count = metrics_[i];
        if (++count == 1) {
            GW_CHECK(metric.event == Event::Scheduled && metric.reason == Reason::None);
        } else {
            GW_CHECK(count == 2);
            GW_CHECK(metric.event == (i == 0 ? Event::Dropped : Event::Sent));
            GW_CHECK(metric.reason == (i == 0 ? Reason::OfflineSession : Reason::None));
        }
    }

    void checkPending() const {
        const auto p = progress_->snapshot();
        GW_CHECK(!p.complete && p.scheduledEndpoints == 2 && p.acceptedEndpoints == 1);
        GW_CHECK(p.droppedEndpoints == 0 && p.outstandingTasks == 1 && p.outstandingBytes == castBytes);
        const auto budget = dispatcher_.outstanding();
        GW_CHECK(budget.tasks == 1 && budget.bytes == castBytes);
    }

    void stopFromHandler(const game::GameCommand& command) {
        const auto q = logic_->queueSnapshot();
        GW_CHECK(q.accepting && q.accepted == 3 && q.depth == 1 && q.queuedBytes == requests[2].size());
        checkPending();
        GW_CHECK(accepting_.exchange(false));
        dispatcher_.shutdown();
        stopped_ = server_.stopGracefully({5s});
        GW_CHECK(stopped_.wait_for(0s) == std::future_status::timeout);
        const auto drop = logic_->stop();
        GW_CHECK(drop.droppedCommands == 1 && drop.droppedBytes == requests[2].size());
        GW_CHECK(logic_->submit(command) == game::SubmitResult::Stopped);
        std::printf("pending handler-stop accepted=3 queued=1 broadcastTasks=1 broadcastBytes=%zu\n",
                    castBytes);
    }

    void retireSessions() {
        management_.assertInLoopThread();
        GW_CHECK(!accepting_ && sessions_.size() == 2 && !dispatcher_.accepting());
        repeated_ = server_.stopGracefully({5s});
        // An admitted post still owes its terminal callback after revocation.
        GW_CHECK(sessions_.postHeartbeat({2}, [this](DispatchResult result) {
            management_.assertInLoopThread();
            GW_CHECK(result == DispatchResult::Shutdown && ++terminal_ == 1);
            revoked_.set_value();
        }) == DispatchResult::Accepted);
        sessions_.shutdown();
        GW_CHECK(sessions_.size() == 0);
        GW_CHECK(sessions_.postHeartbeat({2}, [](auto) { GW_CHECK(false); }) == DispatchResult::Shutdown);
    }

    net::EventLoop& management_;
    net::EventLoop& logicOwner_;
    TestGate beforeTick_, beforeSend_;
    std::array<std::promise<void>, 2> joined_;
    std::promise<void> filled_, revoked_;
    std::array<net::EventLoopExecutor, 2> owners_;
    std::array<std::weak_ptr<net::TcpConnection>, 2> connections_;
    std::array<std::weak_ptr<transport::TransportEndpoint>, 2> endpoints_;
    std::array<std::size_t, 2> metrics_{};  // one writer per N, read after worker join
    std::atomic<std::size_t> connected_{0}, disconnected_{0};
    std::atomic<bool> accepting_{true};
    std::size_t submitted_{}, terminal_{};  // M
    std::size_t handled_{}, suppressed_{}, ticks_{};  // L
    std::unique_ptr<game::LogicLoop> logic_;
    net::TcpServerStopFuture stopped_, repeated_;
    std::shared_ptr<broadcast::DispatchProgress> progress_;
    session::SessionManager sessions_;
    broadcast::BroadcastDispatcher dispatcher_;
    net::TcpServer server_;
};

}  // namespace

void pendingStop() {
    net::EventLoopThread managementThread, logicThread;
    auto& management = *managementThread.startLoop();
    auto& logic = *logicThread.startLoop();
    auto test = on(management, [&] { return std::make_unique<PendingCase>(management, logic); });
    on(logic, [&] { test->startLogic(); });
    const auto address = on(management, [&] { return test->start(); });
    test->exercise(address);
    on(management, [&] {
        test->verify();
        test.reset();
    });
    logicThread.stop();
    managementThread.stop();
}

}  // namespace gateway
