// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "Peer.h"

#include <gamenet/core/net/EventLoopThread.h>

#include <initializer_list>
#include <functional>

namespace gateway {

void join(Peer& peer, const std::string& player);
void clientRoundTrip();
void clientRecovery();
void clientSessions();
void clientBurst();
void clientRestart();
void clientEndurance(unsigned windows, int pid, std::string_view study = {});
void soak(std::size_t waves, int pid);
#ifdef GATEWAY_SOAK_STORAGE
namespace storage {
void start();
void admitting(bool active);
void snapshot(char* record, std::size_t capacity);
void stop();
}
#endif
#if defined(GATEWAY_PAGE_PROBE) || (defined(GATEWAY_RECOVERY_PROBE) && defined(_WIN32))
void inspectPages(std::size_t ticket);
#endif
#ifdef GATEWAY_RECOVERY_PROBE
void recoverySample(unsigned ticket);
#endif
#ifdef GATEWAY_RECOVERY_STORAGE
namespace recovery_storage {
#ifdef GATEWAY_RSS_PROBE
// The coordinator alone issues these after all owner callbacks have returned.
inline void inspectRss(const char* tag) {
    std::printf("cr63 point=%s\n", tag);
    GW_CHECK(std::fflush(stdout) == 0 && std::getchar() == '\n');
}
#endif
#if defined(_WIN32) && defined(GATEWAY_RECOVERY_PROBE)
void reportOwners();
#endif
void begin();
void finish();
void sample(char* out, std::size_t size);
}
#endif
void overload(std::size_t rounds, int pid, bool resources = false);

class Scenario {
public:
    explicit Scenario(Options options = {}) : resources_(options.resources) {
        on(management_, [&] {
#ifdef GATEWAY_RECOVERY_STORAGE
            if (options.endurance) recovery_storage::markResident();
#endif
            gateway_ = std::make_unique<Gateway>(management_, logic_, options, gate_);
        });
        on(logic_, [&] {
#ifdef GATEWAY_RECOVERY_STORAGE
            if (options.endurance) recovery_storage::markResident();
#endif
            gateway_->startLogic();
        });
        address = on(management_, [&] { return gateway_->start(); });
    }

    net::InetAddress address;

    // This runs on the coordinator. Never await a supervisor on M, L or N.
    void sample(const char* point);
    net::TcpServerStopFuture drainRestart(RestartTicket* original, std::function<void()> duringDrain = {});

    template<class Predicate>
    Observations wait(const char* stage, Predicate ready) {
        const auto deadline = Clock::now() + 5s;
        for (;;) {
            auto state = on(management_, [&] { return gateway_->observe(); });
            if (ready(state)) return state;
            if (Clock::now() >= deadline) {
                std::fprintf(stderr, "timeout at %s: connected=%zu online=%zu buffered=%zu "
                             "pending=%zu commands=%zu outputs=%zu stale=%zu offline=%zu "
                             "late=%zu outstanding=%zu depth=%zu bytes=%zu full=%zu "
                             "highWater=%zu pendingScopes=%zu\n", stage, state.connections,
                             state.online, state.buffered, state.pendingFrames,
                             state.submitted, state.outputs, state.logicDrops, state.offlineTargets,
                             state.lateDisconnects, state.outstandingTasks, state.queueDepth,
                             state.queueBytes, state.queueFull, state.highWater, state.pendingScopes);
                std::abort();
            }
            std::this_thread::sleep_for(1ms);
        }
    }

    void bind(Id attempt, bool expected) {
        GW_CHECK(on(management_, [&] { return gateway_->finishBinding(attempt); }) == expected);
    }

    void advance(std::chrono::milliseconds offset, std::size_t expired = 0) {
        on(management_, [&] { gateway_->advance(offset, expired); });
    }

    // No new traffic until retirement is observed. Peer receipt alone
    // cannot prove that the network owner has released the write.
    void onlineBaseline(std::size_t live, std::size_t retired) {
        wait("online settlement", [&](const auto& s) {
            return s.online == live && s.connections == live && s.disconnected == retired &&
                   on(management_, [&] { return gateway_->onlineSettled(live, retired); });
        });
    }

    void resume(Stage stage) {
        if (stage == Stage::Management || stage == Stage::Plan) {
            on(management_, [&] { gateway_->resumeManagement(); });
        } else {
            gate_.release();
        }
    }

    void checkSlowReader(bool paused) {
        auto result = on(management_, [&] { return gateway_->checkSlowReader(paused); });
        GW_CHECK(result.wait_for(5s) == std::future_status::ready);
        result.get();
    }

    void holdLogic() {
        GW_CHECK(logic_.executor().post([this] { gate_.pause(); }) == net::PostResult::Accepted);
        wait("logic gate", [](const auto& s) { return s.gateEntered; });
    }

    template<class Task>
    auto inspect(Task task) {
        return on(management_, [&] { return task(*gateway_); });
    }

    std::shared_ptr<QueueGates> armQueue() {
        return on(logic_, [&] { return gateway_->armQueue(); });
    }

    void releaseLogic() { gate_.release(); }

    std::shared_ptr<TestGate> pauseLogic() {
        auto gate = std::make_shared<TestGate>();
        GW_CHECK(logic_.executor().post([gate] { gate->pause(); }) == net::PostResult::Accepted);
        wait("burst logic gate", [&](const auto&) { return gate->entered(); });
        return gate;
    }

    std::shared_ptr<TestGate> armHandler() {
        return on(logic_, [&] { return gateway_->armHandler(); });
    }

    void replayOffline() {
        on(management_, [&] { gateway_->replayOffline(); });
    }

    void drain(std::initializer_list<Peer*> active, std::size_t peers,
               std::size_t commands, std::size_t broadcasts = 0, Peer* pendingOutput = nullptr) {
        wait("before drain", [&](const auto& s) {
            return s.connections == active.size() && s.online == active.size() &&
                   s.baseConnections == active.size() && s.outputs + s.logicDrops == commands &&
                   s.completedBroadcasts == broadcasts && s.outstandingTasks == 0 &&
                   (commands != 0 || s.pendingScopes == 0);
        });
        auto done = on(management_, [&] {
            return gateway_->stop(active.size(), commands, pendingOutput != nullptr);
        });
        // The zero deadline of a second observer must not shorten the drain.
        const auto repeated = gateway_->observeStop();
        if (active.size() != 0) {
            GW_CHECK(done.wait_for(0s) == std::future_status::timeout);
            GW_CHECK(repeated.wait_for(0s) == std::future_status::timeout);
        }
        on(logic_, [&] { gateway_->retireLogic(commands); });
        if (pendingOutput) pendingOutput->expectBlocks();
        for (auto* peer : active) peer->expectEof();
        // Received all bytes and FIN, but the peer write halves are still open.
        if (active.size() != 0) GW_CHECK(done.wait_for(0s) == std::future_status::timeout);
        for (auto* peer : active) peer->close();
        GW_CHECK(done.wait_for(7s) == std::future_status::ready);
        const auto late = gateway_->observeStop();
        GW_CHECK(repeated.wait_for(0s) == std::future_status::ready);
        GW_CHECK(late.wait_for(0s) == std::future_status::ready);
        GW_CHECK(&done.get() == &repeated.get() && &done.get() == &late.get());
        GW_CHECK(done.get().outcome == net::TcpServerStopOutcome::Drained);
        GW_CHECK(done.get().initialConnectionCount == active.size());
        GW_CHECK(done.get().forcedConnectionCount == 0);
        // Join has completed. All worker notifications precede this final
        // management barrier. The logic owner is still alive.
        on(management_, [&] {
            gateway_->verifyReleased(peers, broadcasts);
            gateway_.reset();
        });
        GW_CHECK(&done.get() == &late.get() && done.get().outcome == net::TcpServerStopOutcome::Drained);
        std::printf("drain observers=3 initial=%zu forced=0 backlog=%d workerExits=2\n",
                    done.get().initialConnectionCount, pendingOutput != nullptr);
        logicThread_.stop();
        managementThread_.stop();
    }

private:
    const bool resources_;
    const Clock::time_point origin_{Clock::now()};
    std::size_t sample_{};
    TestGate gate_;
    net::EventLoopThread managementThread_, logicThread_;
    net::EventLoop& management_ = *managementThread_.startLoop();
    net::EventLoop& logic_ = *logicThread_.startLoop();
    std::unique_ptr<Gateway> gateway_;
};

}  // namespace gateway
