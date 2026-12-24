// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "gamenet/core/net/TcpServer.h"

#include "gamenet/core/net/EventLoop.h"
#include "gamenet/core/net/Socket.h"
#include "gamenet/core/net/SocketsOps.h"
#include "gamenet/core/net/TcpConnection.h"
#include "gamenet/core/net/TimerId.h"
#include "detail/EventLoopLifecycleRegistry.h"

#include "gamenet/core/base/Logger.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gamenet::net {

void TcpServerStopOptions::validate() const {
    if (drainTimeout < std::chrono::milliseconds::zero()) {
        throw std::invalid_argument("TcpServer drain timeout must not be negative");
    }
}

void TcpServerAdmissionOptions::validate() const {
    if (maxConnectionAttemptsPerPeerPerWindow > 0 &&
        connectionAttemptWindow <= std::chrono::milliseconds::zero()) {
        throw std::invalid_argument(
            "TcpServer connection-attempt window must be positive when rate limiting is enabled");
    }
    if (maxConnectionAttemptsPerPeerPerWindow > 0 &&
        maxTrackedPeerAddresses == 0) {
        throw std::invalid_argument(
            "TcpServer tracked-peer capacity must be positive when rate limiting is enabled");
    }
    if (unauthenticatedTimeout < std::chrono::milliseconds::zero()) {
        throw std::invalid_argument(
            "TcpServer unauthenticated timeout must not be negative");
    }
    if (authenticationDeadlineResolution <=
        std::chrono::milliseconds::zero()) {
        throw std::invalid_argument(
            "TcpServer authentication deadline resolution must be positive");
    }
    if (maxAuthenticationTimeoutsPerAdvance == 0) {
        throw std::invalid_argument(
            "TcpServer authentication deadline budget must be positive");
    }
}

void TcpServerOutputMemoryOptions::validate() const {
    loop.validate();
    server.validate();
}

struct TcpServer::GracefulStopState {
    GracefulStopState()
        : future(promise.get_future().share()) {}

    bool complete(TcpServerStopResult result) {
        std::lock_guard lock(mutex);
        if (completed) {
            return false;
        }
        completed = true;
        promise.set_value(result);
        return true;
    }

    bool isCompleted() const {
        std::lock_guard lock(mutex);
        return completed;
    }

    // Base-loop only. The timer owns a reference to this state and public
    // cancellation may already be sealed when the server is destroyed.
    void retireDrainTimer(EventLoop& base) {
        if (timeoutTimer.valid()) {
            detail::EventLoopLifecycleRegistry::retireTimer(base, timeoutTimer);
        }
    }

    std::promise<TcpServerStopResult> promise;
    TcpServerStopFuture future;
    mutable std::mutex mutex;
    bool completed{false};
    bool observed{false};  // protected by TcpServer::gracefulStopMutex_
    bool begun{false};
    bool forceStarted{false};
    std::size_t initialConnectionCount{0};
    std::size_t forcedConnectionCount{0};
    TcpServerStopOptions options;
    TimerId timeoutTimer;
};

struct TcpServer::WorkerStopParticipant
    : std::enable_shared_from_this<WorkerStopParticipant> {
    enum class Command {
        None,
        Graceful,
        Force,
        Retire,  // destruction. Base bookkeeping is already released.
    };

    struct EstablishmentRollback {
        enum class Resolution {
            Arming,
            AwaitingOwnerEstablishment,
            OwnerDestroyedAwaitingBaseRollback,
            BaseRollbackInProgress,
            Disarmed,
            DestroyOnOwner,
        };

        Resolution resolution{Resolution::Arming};
        TcpConnectionPtr connection;
    };

    explicit WorkerStopParticipant(
        EventLoop* loopValue,
        EventLoopLifecycleSource baseSourceValue)
        : loop(loopValue),
          baseSource(std::move(baseSourceValue)) {}

    EventLoop* loop;
    EventLoopLifecycleSource source;
    EventLoopLifecycleSource baseSource;
    std::mutex mutex;
    std::uint64_t generation{0};
    Command command{Command::None};
    bool commandStarted{false};
    bool forceIssued{false};
    bool locallyQuiet{false};
    bool quietReported{false};
    bool baseReleased{false};
    bool ackReported{false};
    std::vector<TcpConnectionPtr> connections;
    std::vector<std::string> connectionNames;
    std::unordered_set<std::string> pendingConnectionNames;
    std::vector<std::shared_ptr<EstablishmentRollback>>
        establishmentRollbacks;

    // Owner-only until close. Splice the reserved entry across both
    // directions of the handshake without allocating in a close callback.
    using Entries = std::list<TcpConnectionPtr>;
    Entries live;
    Entries closed;    // mutex, owner -> base
    Entries released;  // mutex, base -> owner
    void retireOnOwner();
    bool establishOnOwner(const TcpConnectionPtr& connection);
};

struct TcpServer::AggregateStopState {
    std::uint64_t generation{0};
    TcpServerStopOutcome outcome{TcpServerStopOutcome::Drained};
    bool forceStarted{false};
    bool joined{false};
    std::shared_ptr<GracefulStopState> gracefulState;
    std::vector<std::shared_ptr<WorkerStopParticipant>> participants;
};

TcpServer::TcpServer(EventLoop* loop, const InetAddress& listenAddr, std::string name, bool reusePort)
    : loop_(loop),
      name_(std::move(name)),
      acceptor_(std::make_unique<Acceptor>(loop, listenAddr, reusePort)),
      threadPool_(std::make_unique<EventLoopThreadPool>(loop, name_)),
      serverOutputBudget_(
          std::make_shared<TcpOutputMemoryBudget>(
              outputMemoryOptions_.server)) {
    acceptor_->setNewConnectionCallback(
        [this](SocketFd sockfd, const InetAddress& peerAddr) { newConnection(sockfd, peerAddr); });

    std::weak_ptr<void> lifetime = lifetimeToken_;
    auto source = detail::EventLoopLifecycleRegistry::attach(
        *loop_,
        [this, lifetime] {
            if (lifetime.lock()) {
                driveStopLifecycleInLoop();
            }
        });
    stopLifecycleSource_ =
        std::make_shared<EventLoopLifecycleSource>(std::move(source));
}

TcpServer::~TcpServer() {
    loop_->assertInLoopThread();
    {
        // Seal admission before any teardown callback. A worker may still
        // be submitting a mark until the pool joins below.
        std::lock_guard lock(stopLifecycleMutex_);
        startupPhase_.store(StartupPhase::Destroying, std::memory_order_release);
        lifetimeToken_.reset();
    }
    const auto gracefulState = gracefulStopStateSnapshot();
    if (gracefulState) {
        gracefulState->retireDrainTimer(*loop_);
        gracefulState->complete(TcpServerStopResult{
            .outcome = TcpServerStopOutcome::ServerDestroyed,
            .initialConnectionCount = gracefulState->initialConnectionCount,
            .forcedConnectionCount = connections_.size(),
        });
    }
    if (acceptor_->listening()) {
        acceptor_->stop();
    }
    acceptor_->setNewConnectionCallback({});
    retireConnectionsInLoop();
    threadPool_->stop();
    clearStopParticipantsAfterJoin();
    std::shared_ptr<EventLoopLifecycleSource> stopSource;
    {
        std::lock_guard lock(stopLifecycleMutex_);
        stopSource = std::move(stopLifecycleSource_);
    }
    if (stopSource) {
        detail::EventLoopLifecycleRegistry::detach(*loop_, *stopSource);
    }
}

void TcpServer::assertConfigurable(const char* operation) const {
    loop_->assertInLoopThread();
    if (startupPhase_.load(std::memory_order_relaxed) != StartupPhase::Idle) {
        throw std::logic_error(
            std::string("TcpServer ") + operation +
            " must be configured before start");
    }
}

void TcpServer::setThreadNum(int numThreads) {
    assertConfigurable("thread count");
    threadPool_->setThreadNum(numThreads);
}

void TcpServer::setLoopSelectionPolicy(EventLoopSelectionPolicy policy) {
    assertConfigurable("loop selection policy");
    threadPool_->setLoopSelectionPolicy(policy);
}

void TcpServer::setThreadInitCallback(ThreadInitCallback cb) {
    assertConfigurable("thread-init callback");
    threadInitCallback_ = std::move(cb);
}

void TcpServer::setConnectionCallback(ConnectionCallback cb) {
    assertConfigurable("connection callback");
    connectionCallback_ = std::move(cb);
}

void TcpServer::setMessageCallback(MessageCallback cb) {
    assertConfigurable("message callback");
    messageCallback_ = std::move(cb);
}

void TcpServer::setHighWaterMarkCallback(HighWaterMarkCallback cb, std::size_t highWaterMark) {
    assertConfigurable("high-water callback");
    highWaterMarkCallback_ = std::move(cb);
    highWaterMark_ = highWaterMark;
}

void TcpServer::setWriteCompleteCallback(WriteCompleteCallback cb) {
    assertConfigurable("write-complete callback");
    writeCompleteCallback_ = std::move(cb);
}

void TcpServer::setCloseInfoCallback(CloseInfoCallback cb) {
    assertConfigurable("close-info callback");
    closeInfoCallback_ = std::move(cb);
}

void TcpServer::setConnectionBackpressureOptions(
    TcpConnectionBackpressureOptions options) {
    assertConfigurable("backpressure options");
    options.validate();
    backpressureOptions_ = options;
}

void TcpServer::setOutputMemoryOptions(
    TcpServerOutputMemoryOptions options) {
    assertConfigurable("output-memory options");
    options.validate();
    auto serverBudget =
        std::make_shared<TcpOutputMemoryBudget>(options.server);
    outputMemoryOptions_ = std::move(options);
    serverOutputBudget_ = std::move(serverBudget);
}

void TcpServer::setAcceptErrorCallback(AcceptorErrorCallback cb) {
    assertConfigurable("accept-error callback");
    acceptErrorCallback_ = std::move(cb);
    acceptor_->setErrorCallback(acceptErrorCallback_);
}

void TcpServer::setIocpAcceptDepth(std::size_t depth) {
    assertConfigurable("IOCP accept depth");
    acceptor_->setIocpAcceptDepth(depth);
}

void TcpServer::setCallbackExceptionHandler(
    TcpConnectionCallbackExceptionHandler cb) {
    assertConfigurable("callback exception handler");
    callbackExceptionHandler_ = std::move(cb);
}

void TcpServer::setAdmissionOptions(TcpServerAdmissionOptions options) {
    assertConfigurable("admission options");
    options.validate();
    admissionOptions_ = options;
}

void TcpServer::setAdmissionMetricCallback(
    TcpServerAdmissionMetricCallback cb) {
    assertConfigurable("admission metric callback");
    admissionMetricCallback_ = std::move(cb);
}

PostResult TcpServer::tryMarkConnectionAuthenticated(
    const TcpConnectionPtr& connection) noexcept {
    if (!connection) {
        return PostResult::OwnerUnavailable;
    }

    const std::weak_ptr<TcpConnection> identity = connection;
    if (loop_->isInLoopThread()) {
        if (!lifetimeToken_) {
            return PostResult::OwnerUnavailable;
        }
        markConnectionAuthenticatedInLoop(connection->name(), identity);
        return PostResult::Accepted;
    }
    std::weak_ptr<void> lifetime;
    {
        // Copy the weak token while revocation is excluded. Never hold
        // this lock across executor admission or an observer callback.
        std::lock_guard lock(stopLifecycleMutex_);
        if (!lifetimeToken_) {
            return PostResult::OwnerUnavailable;
        }
        lifetime = lifetimeToken_;
    }
    try {
        return loop_->executor().post(
            [this, lifetime, identity, name = connection->name()] {
                if (lifetime.lock()) {
                    markConnectionAuthenticatedInLoop(name, identity);
                }
            });
    } catch (...) {
        return PostResult::QueueFull;
    }
}

TcpServerAdmissionStats TcpServer::admissionStats() const noexcept {
    return TcpServerAdmissionStats{
        .accepted = acceptedConnections_.load(std::memory_order_relaxed),
        .rejectedConnectionLimit =
            rejectedConnectionLimit_.load(std::memory_order_relaxed),
        .rejectedPerPeerLimit =
            rejectedPerPeerLimit_.load(std::memory_order_relaxed),
        .rejectedPerPeerRateLimit =
            rejectedPerPeerRateLimit_.load(std::memory_order_relaxed),
        .rejectedPeerTrackingCapacity =
            rejectedPeerTrackingCapacity_.load(std::memory_order_relaxed),
        .authenticated =
            authenticatedConnections_.load(std::memory_order_relaxed),
        .authenticationTimedOut =
            authenticationTimeouts_.load(std::memory_order_relaxed),
        .activeConnections =
            activeAdmissionConnections_.load(std::memory_order_relaxed),
    };
}

TcpServerOutputMemoryStats
TcpServer::outputMemoryStats() const {
    TcpServerOutputMemoryStats stats;
    std::lock_guard lock(outputMemoryBudgetsMutex_);
    stats.loops.reserve(loopOutputBudgets_.size());
    for (const auto& [loop, budget] : loopOutputBudgets_) {
        (void)loop;
        stats.loops.push_back(budget->snapshot());
    }
    stats.server = serverOutputBudget_->snapshot();
    if (outputMemoryOptions_.global) {
        stats.global = outputMemoryOptions_.global->snapshot();
    }
    return stats;
}

const InetAddress& TcpServer::listenAddress() const noexcept {
    return acceptor_->listenAddress();
}

std::size_t TcpServer::connectionCount() const {
    loop_->assertInLoopThread();
    if (aggregateStopState_ && aggregateStopState_->forceStarted) {
        // Compatibility view: immediate/forced stop logically detaches every
        // connection at commit time. Internal ownership remains in the base
        // map until worker cleanup is quiet and BaseReleased can be published.
        return 0;
    }
    return connections_.size();
}

void TcpServer::start() {
    loop_->assertInLoopThread();
    if (startupPhase_.load(std::memory_order_relaxed) != StartupPhase::Idle) {
        return;
    }
    startupPhase_.store(StartupPhase::Initializing, std::memory_order_relaxed);

    if (stopped_) {
        // A caller may have observed AlreadyStopped after failed init.
        // Existing futures keep their result, but a retry needs its own stop.
        std::lock_guard lock(gracefulStopMutex_);
        if (gracefulStopState_ && gracefulStopState_->isCompleted()) {
            gracefulStopState_.reset();
        }
    }
    stopped_ = false;
    try {
        std::weak_ptr<void> lifetime = lifetimeToken_;
        const auto userThreadInit = threadInitCallback_;
        threadPool_->start(
            [this, lifetime, userThreadInit](EventLoop* workerLoop) {
                if (!lifetime.lock()) {
                    return;
                }
                auto loopBudget =
                    std::make_shared<TcpOutputMemoryBudget>(
                        outputMemoryOptions_.loop);
                {
                    std::lock_guard lock(outputMemoryBudgetsMutex_);
                    loopOutputBudgets_.emplace(
                        workerLoop,
                        std::move(loopBudget));
                }
                registerWorkerStopParticipant(workerLoop);
                if (userThreadInit) {
                    userThreadInit(workerLoop);
                }
            });
    } catch (...) {
        clearStopParticipantsAfterJoin();
        {
            std::lock_guard lock(outputMemoryBudgetsMutex_);
            loopOutputBudgets_.clear();
        }
        stopped_ = true;
        startupPhase_.store(StartupPhase::Idle, std::memory_order_relaxed);
        driveStopLifecycleInLoop();
        throw;
    }
    startupPhase_.store(StartupPhase::Started, std::memory_order_relaxed);
    driveStopLifecycleInLoop();
    if (stopped_) {
        return;
    }
    std::weak_ptr<void> lifetime = lifetimeToken_;
    loop_->runInLoop([this, lifetime] {
        if (lifetime.lock()) {
            acceptor_->listen();
        }
    });
}

void TcpServer::stop() {
    if (startupPhase_.load(std::memory_order_acquire) == StartupPhase::Destroying) {
        return;
    }
    immediateStopRequested_.store(true, std::memory_order_release);
    if (loop_->isInLoopThread()) {
        driveStopLifecycleInLoop();
        return;
    }
    (void)signalStopLifecycle();
}

TcpServerStopFuture TcpServer::stopGracefully(TcpServerStopOptions options) {
    options.validate();

    std::shared_ptr<GracefulStopState> state;
    {
        std::lock_guard lock(gracefulStopMutex_);
        if (gracefulStopState_) {
            gracefulStopState_->observed = true;
            return gracefulStopState_->future;
        }
        state = std::make_shared<GracefulStopState>();
        state->observed = true;
        state->options = options;
        gracefulStopState_ = state;
        if (startupPhase_.load(std::memory_order_acquire) == StartupPhase::Destroying) {
            state->complete(TcpServerStopResult{
                .outcome = TcpServerStopOutcome::ServerDestroyed,
            });
            return state->future;
        }
    }

    if (loop_->isInLoopThread()) {
        driveStopLifecycleInLoop();
        return state->future;
    }

    const PostResult admitted = signalStopLifecycle();
    if (admitted != PostResult::Accepted) {
        state->complete(TcpServerStopResult{
            .outcome = TcpServerStopOutcome::SchedulingFailed,
        });
        std::lock_guard lock(gracefulStopMutex_);
        if (gracefulStopState_ == state) {
            gracefulStopState_.reset();
        }
    }
    return state->future;
}

PostResult TcpServer::signalStopLifecycle() noexcept {
    std::shared_ptr<EventLoopLifecycleSource> source;
    {
        std::lock_guard lock(stopLifecycleMutex_);
        source = stopLifecycleSource_;
    }
    if (!source) {
        return PostResult::OwnerUnavailable;
    }
    return source->signal();
}

void TcpServer::registerWorkerStopParticipant(EventLoop* workerLoop) {
    workerLoop->assertInLoopThread();

    std::shared_ptr<EventLoopLifecycleSource> baseSource;
    {
        std::lock_guard lock(stopLifecycleMutex_);
        baseSource = stopLifecycleSource_;
    }
    if (!baseSource) {
        throw std::logic_error(
            "TcpServer base lifecycle source is unavailable");
    }

    auto participant =
        std::make_shared<WorkerStopParticipant>(
            workerLoop,
            *baseSource);
    // Reserve ownership before attaching the callback. A failed vector
    // allocation cannot leave an untracked node on the base loop.
    workerStopParticipants_.push_back(participant);
    participant->source = detail::EventLoopLifecycleRegistry::attach(
        *workerLoop,
        [participant] {
            driveWorkerStopParticipant(participant);
        });
}

void TcpServer::clearStopParticipantsAfterJoin() {
    loop_->assertInLoopThread();
    // Pool rollback or stop has already destroyed worker loops. Only the
    // zero-worker participant can still be retained by a live registry.
    for (const auto& participant : workerStopParticipants_) {
        if (participant->loop == loop_) {
            detail::EventLoopLifecycleRegistry::detach(*loop_, participant->source);
        }
    }
    workerStopParticipants_.clear();
}

namespace {

template <typename Participant, typename Rollback>
void resolveEstablishmentRollback(
    const std::shared_ptr<Participant>& participant,
    const std::shared_ptr<Rollback>& rollback,
    bool destroyOnOwner) {
    if (!participant || !rollback) {
        return;
    }

    {
        std::lock_guard lock(participant->mutex);
        using Resolution = decltype(rollback->resolution);
        if (rollback->resolution != Resolution::Arming &&
            rollback->resolution !=
                Resolution::AwaitingOwnerEstablishment) {
            return;
        }
        rollback->resolution = destroyOnOwner
            ? Resolution::DestroyOnOwner
            : Resolution::Disarmed;
    }

    // The original Accepted signal remains a final-drain obligation. This
    // notification only shortens the resolution latency when it can merge.
    (void)participant->source.signal();
}

template <typename Participant, typename Rollback>
void rollbackOwnerEstablishmentFailure(
    const std::shared_ptr<Participant>& participant,
    const std::shared_ptr<Rollback>& rollback,
    const TcpConnectionPtr& connection) {
    connection->connectDestroyed();

    bool notifyBase = false;
    {
        std::lock_guard lock(participant->mutex);
        using Resolution = decltype(rollback->resolution);
        if (rollback->resolution ==
            Resolution::AwaitingOwnerEstablishment) {
            rollback->resolution =
                Resolution::OwnerDestroyedAwaitingBaseRollback;
            notifyBase = true;
        }
    }
    if (notifyBase) {
        (void)participant->baseSource.signal();
    }
}

template <typename Participant>
bool drainEstablishmentRollbacks(
    const std::shared_ptr<Participant>& participant) {
    participant->loop->assertInLoopThread();
    bool hasArmingRecord = false;

    for (;;) {
        using Rollback = typename Participant::EstablishmentRollback;
        std::shared_ptr<Rollback> resolved;
        TcpConnectionPtr rejectedConnection;
        {
            std::lock_guard lock(participant->mutex);
            const auto found = std::find_if(
                participant->establishmentRollbacks.begin(),
                participant->establishmentRollbacks.end(),
                [](const auto& candidate) {
                    using Resolution = decltype(candidate->resolution);
                    return candidate->resolution == Resolution::Disarmed ||
                        candidate->resolution ==
                            Resolution::DestroyOnOwner;
                });
            if (found == participant->establishmentRollbacks.end()) {
                hasArmingRecord = std::any_of(
                    participant->establishmentRollbacks.begin(),
                    participant->establishmentRollbacks.end(),
                    [](const auto& candidate) {
                        using Resolution = decltype(candidate->resolution);
                        return candidate->resolution == Resolution::Arming;
                    });
                break;
            }
            resolved = std::move(*found);
            participant->establishmentRollbacks.erase(found);
            using Resolution = decltype(resolved->resolution);
            if (resolved->resolution ==
                Resolution::DestroyOnOwner) {
                rejectedConnection = std::move(resolved->connection);
            }
        }

        if (rejectedConnection) {
            rejectedConnection->connectDestroyed();
            // Enforce that the final rollback owner is released here on the
            // selected EventLoop, before the local record is destroyed.
            rejectedConnection.reset();
        }
    }

    return hasArmingRecord;
}

}  // namespace

void TcpServer::driveStopLifecycleInLoop() {
    loop_->assertInLoopThread();
    // A zero-worker initializer can re-enter stop before pool startup has
    // committed. Do not signal a participant that may still be rolled back.
    const auto phase = startupPhase_.load(std::memory_order_relaxed);
    if (phase == StartupPhase::Initializing || phase == StartupPhase::Destroying) {
        return;
    }

    for (const auto& participant : workerStopParticipants_) {
        releaseClosedConnectionsInLoop(participant);
        for (;;) {
            using Rollback =
                WorkerStopParticipant::EstablishmentRollback;
            std::shared_ptr<Rollback> rollback;
            {
                std::lock_guard lock(participant->mutex);
                const auto found = std::find_if(
                    participant->establishmentRollbacks.begin(),
                    participant->establishmentRollbacks.end(),
                    [](const auto& candidate) {
                        return candidate->resolution ==
                            Rollback::Resolution::
                                OwnerDestroyedAwaitingBaseRollback;
                    });
                if (found == participant->establishmentRollbacks.end()) {
                    break;
                }
                rollback = *found;
                rollback->resolution =
                    Rollback::Resolution::BaseRollbackInProgress;
            }

            if (const auto& connection = rollback->connection) {
                const auto current = connections_.find(connection->name());
                if (current != connections_.end() &&
                    current->second == connection) {
                    connections_.erase(current);
                    threadPool_->recordConnectionClosed(
                        connection->getLoop());
                    releaseConnectionAdmission(connection->name());
                }
            }

            {
                std::lock_guard lock(participant->mutex);
                if (rollback->resolution ==
                    Rollback::Resolution::BaseRollbackInProgress) {
                    rollback->resolution =
                        Rollback::Resolution::Disarmed;
                }
                // A pending owner visit can consume Disarmed as soon as we
                // unlock. Leave the linked record as the sole rollback owner.
                rollback.reset();
            }
            // Base bookkeeping no longer owns the failed connection. The
            // participant callback now reclaims the rollback record and its
            // final connection reference on the selected owner loop.
            (void)participant->source.signal();
        }
    }

    const auto gracefulState = gracefulStopStateSnapshot();
    if (gracefulState &&
        !gracefulState->isCompleted() &&
        !gracefulState->begun) {
        gracefulState->begun = true;
        beginGracefulStopInLoop(
            gracefulState,
            gracefulState->options);
    }

    if (immediateStopRequested_.exchange(
            false,
            std::memory_order_acq_rel)) {
        stopInLoop();
    }

    consumeWorkerStopNotificationsInLoop();
}

void TcpServer::beginAggregateStopInLoop(
    const std::shared_ptr<GracefulStopState>& gracefulState,
    TcpServerStopOutcome outcome,
    bool force) {
    loop_->assertInLoopThread();
    if (aggregateStopState_) {
        if (force) {
            requestAggregateForceInLoop(outcome);
        }
        return;
    }

    stopped_ = true;
    if (acceptor_->listening()) {
        acceptor_->stop();
    }
    acceptor_->setNewConnectionCallback({});

    if (nextStopGeneration_ == 0) {
        throw std::overflow_error(
            "TcpServer stop generation is exhausted");
    }
    auto aggregate = std::make_shared<AggregateStopState>();
    aggregate->generation = nextStopGeneration_++;
    aggregate->outcome = outcome;
    aggregate->forceStarted = force;
    aggregate->gracefulState = gracefulState;
    aggregate->participants = workerStopParticipants_;
    aggregateStopState_ = aggregate;

    std::unordered_map<EventLoop*, std::vector<TcpConnectionPtr>>
        connectionsByLoop;
    for (const auto& [name, connection] : connections_) {
        (void)name;
        (void)connection->cancelPendingEstablishment();
        connectionsByLoop[connection->getLoop()].push_back(connection);
    }

    for (const auto& participant : aggregate->participants) {
        std::vector<TcpConnectionPtr> assigned;
        const auto found = connectionsByLoop.find(participant->loop);
        if (found != connectionsByLoop.end()) {
            assigned = std::move(found->second);
            connectionsByLoop.erase(found);
        }

        {
            std::lock_guard lock(participant->mutex);
            participant->generation = aggregate->generation;
            participant->command =
                force
                ? WorkerStopParticipant::Command::Force
                : WorkerStopParticipant::Command::Graceful;
            participant->commandStarted = false;
            participant->forceIssued = false;
            participant->locallyQuiet = assigned.empty();
            participant->quietReported = false;
            participant->baseReleased = false;
            participant->ackReported = false;
            participant->connections = std::move(assigned);
            participant->connectionNames.clear();
            participant->pendingConnectionNames.clear();
            participant->connectionNames.reserve(
                participant->connections.size());
            participant->pendingConnectionNames.reserve(
                participant->connections.size());
            for (const auto& connection : participant->connections) {
                participant->connectionNames.push_back(
                    connection->name());
                participant->pendingConnectionNames.insert(
                    connection->name());
            }
        }

        const PostResult signaled = participant->source.signal();
        if (signaled != PostResult::Accepted) {
            LOG_ERROR
                << "TcpServer worker aggregate rejected stop generation "
                << aggregate->generation;
        }
    }

    if (!connectionsByLoop.empty()) {
        LOG_FATAL
            << "TcpServer has connections without a worker stop participant";
    }

    if (aggregate->participants.empty()) {
        finishAggregateStopInLoop();
    }
}

void TcpServer::requestAggregateForceInLoop(
    TcpServerStopOutcome outcome) {
    loop_->assertInLoopThread();
    const auto aggregate = aggregateStopState_;
    if (!aggregate || aggregate->joined) {
        return;
    }

    if (outcome == TcpServerStopOutcome::ForcedByImmediateStop ||
        !aggregate->forceStarted) {
        aggregate->outcome = outcome;
    }
    if (aggregate->forceStarted) {
        return;
    }
    aggregate->forceStarted = true;
    aggregate->gracefulState->retireDrainTimer(*loop_);
    aggregate->gracefulState->forceStarted = true;
    aggregate->gracefulState->forcedConnectionCount = connections_.size();

    for (const auto& participant : aggregate->participants) {
        bool signal = false;
        {
            std::lock_guard lock(participant->mutex);
            if (participant->generation != aggregate->generation ||
                participant->ackReported) {
                continue;
            }
            if (participant->command !=
                WorkerStopParticipant::Command::Force) {
                participant->command =
                    WorkerStopParticipant::Command::Force;
                signal = true;
            }
        }
        if (signal) {
            (void)participant->source.signal();
        }
    }
}

bool TcpServer::WorkerStopParticipant::establishOnOwner(
    const TcpConnectionPtr& connection) {
    loop->assertInLoopThread();
    {
        std::unique_lock lock(mutex);
        if (command != Command::None) {
            const auto stopping = command == Command::Retire ? 0 : generation;
            lock.unlock();
            connection->connectDestroyed();
            if (stopping != 0) {
                workerConnectionClosed(shared_from_this(), stopping, connection);
            }
            return true;  // stop took over the rollback
        }
    }

    const auto entry = live.insert(live.end(), connection);
    try {
        const auto weak = weak_from_this();
        connection->setCloseCallback([weak, entry](const TcpConnectionPtr& conn) {
            conn->connectDestroyed();
            const auto participant = weak.lock();
            if (!participant) {
                return;  // base-loop IOCP completion after server destruction
            }
            std::uint64_t stopping = 0;
            {
                std::lock_guard lock(participant->mutex);
                if (participant->command == Command::Retire) {
                    return;  // retirement owns the live entry
                }
                stopping = participant->generation;
                if (stopping == 0) {
                    participant->closed.splice(
                        participant->closed.end(), participant->live, entry);
                }
            }
            if (stopping != 0) {
                participant->live.erase(entry);
                workerConnectionClosed(participant, stopping, conn);
            } else {
                (void)participant->baseSource.signal();
            }
        });
        if (!connection->tryEstablishInLoop()) {
            live.erase(entry);
            return false;
        }
        return true;
    } catch (...) {
        live.erase(entry);
        throw;
    }
}

void TcpServer::WorkerStopParticipant::retireOnOwner() {
    loop->assertInLoopThread();
    // The base no longer owns these records or submits new work. Pending
    // establishment functors retain their connections and observe retirement.
    closed.clear();
    released.clear();
    connections.clear();
    establishmentRollbacks.clear();
    // Synchronous close and callback re-entry leave this iteration stable.
    // Pending IOCP cancellations retain their own connection until close.
    for (const auto& connection : live) {
        connection->forceClose();
    }
    live.clear();
}

void TcpServer::workerConnectionClosed(
    const std::shared_ptr<WorkerStopParticipant>& participant,
    std::uint64_t generation,
    const TcpConnectionPtr& connection) {
    participant->loop->assertInLoopThread();
    bool notifyBase = false;
    {
        std::lock_guard lock(participant->mutex);
        if (participant->generation != generation ||
            participant->ackReported) {
            return;
        }
        if (participant->pendingConnectionNames.erase(
                connection->name()) == 0) {
            return;
        }
        if (participant->pendingConnectionNames.empty()) {
            participant->locallyQuiet = true;
            if (!participant->quietReported) {
                participant->quietReported = true;
                notifyBase = true;
            }
        }
    }
    if (notifyBase) {
        (void)participant->baseSource.signal();
    }
}

void TcpServer::driveWorkerStopParticipant(
    const std::shared_ptr<WorkerStopParticipant>& participant) {
    participant->loop->assertInLoopThread();

    const bool establishmentStillArming =
        drainEstablishmentRollbacks(participant);

    WorkerStopParticipant::Entries released;
    std::uint64_t generation = 0;
    WorkerStopParticipant::Command initialCommand =
        WorkerStopParticipant::Command::None;
    std::vector<TcpConnectionPtr> initialConnections;
    std::vector<TcpConnectionPtr> forceConnections;
    bool notifyBaseQuiet = false;
    bool finishRelease = false;
    std::vector<TcpConnectionPtr> retiring;

    {
        std::unique_lock lock(participant->mutex);
        if (participant->command == WorkerStopParticipant::Command::Retire) {
            lock.unlock();
            participant->retireOnOwner();
            return;
        }
        released.splice(released.end(), participant->released);
        generation = participant->generation;
        if (generation == 0) {
            if (establishmentStillArming) {
                (void)participant->source.signal();
            }
            return;
        }

        if (!participant->commandStarted) {
            // A normal close may have raced the base's stop snapshot.
            // The aggregate now retains every such connection until ack.
            released.splice(released.end(), participant->closed);
            participant->commandStarted = true;
            initialCommand = participant->command;
            initialConnections = participant->connections;
            if (initialCommand ==
                WorkerStopParticipant::Command::Force) {
                participant->forceIssued = true;
            }
        } else if (
            participant->command ==
                WorkerStopParticipant::Command::Force &&
            !participant->forceIssued) {
            participant->forceIssued = true;
            forceConnections = participant->connections;
        }

        if (participant->pendingConnectionNames.empty()) {
            participant->locallyQuiet = true;
            if (!participant->quietReported) {
                participant->quietReported = true;
                notifyBaseQuiet = true;
            }
        }

        if (participant->baseReleased &&
            participant->locallyQuiet &&
            participant->establishmentRollbacks.empty() &&
            !participant->ackReported) {
            retiring.swap(participant->connections);
            participant->connectionNames.clear();
            participant->pendingConnectionNames.clear();
            finishRelease = true;
        }
    }

    for (const auto& connection : initialConnections) {
        if (connection->disconnected()) {
            workerConnectionClosed(
                participant,
                generation,
                connection);
        } else if (
            initialCommand ==
            WorkerStopParticipant::Command::Force) {
            (void)connection->tryForceClose();
        } else {
            (void)connection->tryShutdown();
        }
    }

    for (const auto& connection : forceConnections) {
        if (!connection->disconnected()) {
            (void)connection->tryForceClose();
        }
    }

    // Synchronous force-close callbacks may have transitioned the participant
    // to quiet after the initial snapshot.
    {
        std::lock_guard lock(participant->mutex);
        if (participant->generation == generation &&
            participant->pendingConnectionNames.empty()) {
            participant->locallyQuiet = true;
            if (!participant->quietReported) {
                participant->quietReported = true;
                notifyBaseQuiet = true;
            }
        }
    }

    if (finishRelease) {
        // The last context destructor may itself call stop(). It must see
        // neither a held participant lock nor an already published ack.
        initialConnections.clear();
        forceConnections.clear();
        released.clear();
        retiring.clear();
        std::lock_guard lock(participant->mutex);
        participant->ackReported = true;
    }
    if (notifyBaseQuiet || finishRelease) {
        (void)participant->baseSource.signal();
    }
    if (establishmentStillArming) {
        (void)participant->source.signal();
    }
    if (finishRelease) {
        detail::EventLoopLifecycleRegistry::detach(
            *participant->loop,
            participant->source);
    }
}

void TcpServer::releaseWorkerConnectionsInLoop(
    const std::shared_ptr<WorkerStopParticipant>& participant,
    std::uint64_t generation) {
    loop_->assertInLoopThread();

    std::vector<std::string> connectionNames;
    {
        std::lock_guard lock(participant->mutex);
        if (participant->generation != generation ||
            !participant->locallyQuiet ||
            participant->baseReleased) {
            return;
        }
        connectionNames = participant->connectionNames;
    }

    for (const auto& connectionName : connectionNames) {
        const auto connection = connections_.find(connectionName);
        if (connection != connections_.end()) {
            threadPool_->recordConnectionClosed(
                connection->second->getLoop());
            connections_.erase(connection);
            releaseConnectionAdmission(connectionName);
        }
    }

    {
        std::lock_guard lock(participant->mutex);
        if (participant->generation != generation ||
            participant->baseReleased) {
            return;
        }
        participant->baseReleased = true;
    }
    (void)participant->source.signal();
}

void TcpServer::consumeWorkerStopNotificationsInLoop() {
    loop_->assertInLoopThread();
    const auto aggregate = aggregateStopState_;
    if (!aggregate || aggregate->joined) {
        return;
    }

    for (const auto& participant : aggregate->participants) {
        releaseWorkerConnectionsInLoop(
            participant,
            aggregate->generation);
    }

    bool allAcknowledged = true;
    for (const auto& participant : aggregate->participants) {
        std::lock_guard lock(participant->mutex);
        if (participant->generation != aggregate->generation ||
            !participant->ackReported) {
            allAcknowledged = false;
            break;
        }
    }
    if (allAcknowledged) {
        finishAggregateStopInLoop();
    }
}

void TcpServer::finishAggregateStopInLoop() {
    loop_->assertInLoopThread();
    const auto aggregate = aggregateStopState_;
    if (!aggregate || aggregate->joined) {
        return;
    }
    aggregate->joined = true;

    const auto& state = aggregate->gracefulState;
    state->retireDrainTimer(*loop_);

    clearConnectionAdmission();
    threadPool_->stop();
    // Arrival during join still observes this generation. Only retire
    // an unobserved immediate result, so a later first request can
    // distinguish an already stopped server from a repeated observer.
    {
        std::lock_guard lock(gracefulStopMutex_);
        if (!state->observed && gracefulStopState_ == state) {
            gracefulStopState_.reset();
        }
    }
    state->complete(TcpServerStopResult{
        .outcome = aggregate->outcome,
        .initialConnectionCount = state->initialConnectionCount,
        .forcedConnectionCount = state->forcedConnectionCount,
    });
    aggregateStopState_.reset();
}

void TcpServer::stopInLoop() {
    loop_->assertInLoopThread();
    if (aggregateStopState_) {
        requestAggregateForceInLoop(
            TcpServerStopOutcome::ForcedByImmediateStop);
        return;
    }
    if (stopped_) {
        return;
    }
    // Publish the completion before stopping admission. A foreign caller
    // may have just published a graceful request after the base snapshot.
    std::shared_ptr<GracefulStopState> state;
    {
        std::lock_guard lock(gracefulStopMutex_);
        if (!gracefulStopState_) {
            gracefulStopState_ = std::make_shared<GracefulStopState>();
        }
        state = gracefulStopState_;
    }
    state->begun = true;
    state->forceStarted = true;
    state->initialConnectionCount = connections_.size();
    state->forcedConnectionCount = state->initialConnectionCount;
    beginAggregateStopInLoop(
        state,
        TcpServerStopOutcome::ForcedByImmediateStop,
        true);
}

void TcpServer::beginGracefulStopInLoop(
    const std::shared_ptr<GracefulStopState>& state,
    TcpServerStopOptions options) {
    loop_->assertInLoopThread();
    if (state->isCompleted()) {
        return;
    }
    if (stopped_) {
        state->complete(TcpServerStopResult{
            .outcome = TcpServerStopOutcome::AlreadyStopped,
        });
        return;
    }

    state->initialConnectionCount = connections_.size();
    beginAggregateStopInLoop(
        state,
        TcpServerStopOutcome::Drained,
        false);
    if (state->isCompleted()) {
        return;
    }

    if (options.drainTimeout == std::chrono::milliseconds::zero()) {
        forceGracefulStopInLoop(state, TcpServerStopOutcome::ForcedAfterTimeout);
        return;
    }

    std::weak_ptr<void> lifetime = lifetimeToken_;
    state->timeoutTimer = loop_->runAfter(options.drainTimeout, [this, lifetime, state] {
        state->timeoutTimer = {};
        if (!lifetime.lock()) {
            state->complete(TcpServerStopResult{
                .outcome = TcpServerStopOutcome::ServerDestroyed,
                .initialConnectionCount = state->initialConnectionCount,
                .forcedConnectionCount = state->forcedConnectionCount,
            });
            return;
        }
        forceGracefulStopInLoop(state, TcpServerStopOutcome::ForcedAfterTimeout);
    });
}

void TcpServer::forceGracefulStopInLoop(
    const std::shared_ptr<GracefulStopState>& state,
    TcpServerStopOutcome outcome) {
    loop_->assertInLoopThread();
    if (state->isCompleted() || state->forceStarted) {
        return;
    }
    requestAggregateForceInLoop(outcome);
}

std::shared_ptr<TcpServer::GracefulStopState> TcpServer::gracefulStopStateSnapshot() const {
    std::lock_guard lock(gracefulStopMutex_);
    return gracefulStopState_;
}

void TcpServer::prunePeerRateBuckets(
    std::chrono::steady_clock::time_point now) {
    loop_->assertInLoopThread();
    while (!peerRateExpiries_.empty() &&
           peerRateExpiries_.front().expiresAt <= now) {
        PeerRateExpiry expiry = std::move(peerRateExpiries_.front());
        peerRateExpiries_.pop_front();
        const auto bucket = peerRateBuckets_.find(expiry.peerAddress);
        if (bucket != peerRateBuckets_.end() &&
            bucket->second.generation == expiry.generation &&
            bucket->second.expiresAt <= now) {
            peerRateBuckets_.erase(bucket);
        }
    }
}

bool TcpServer::admitPeer(const std::string& peerAddress) {
    loop_->assertInLoopThread();

    if (admissionOptions_.maxConnectionAttemptsPerPeerPerWindow > 0) {
        const auto now = std::chrono::steady_clock::now();
        prunePeerRateBuckets(now);

        auto bucket = peerRateBuckets_.find(peerAddress);
        if (bucket != peerRateBuckets_.end() && bucket->second.expiresAt <= now) {
            peerRateBuckets_.erase(bucket);
            bucket = peerRateBuckets_.end();
        }

        if (bucket == peerRateBuckets_.end()) {
            if (peerRateBuckets_.size() >=
                admissionOptions_.maxTrackedPeerAddresses) {
                rejectedPeerTrackingCapacity_.fetch_add(
                    1, std::memory_order_relaxed);
                emitAdmissionMetric(
                    TcpServerAdmissionEvent::RejectedPeerTrackingCapacity,
                    peerAddress);
                return false;
            }

            const auto expiresAt =
                now + admissionOptions_.connectionAttemptWindow;
            const std::uint64_t generation = nextPeerRateGeneration_++;
            peerRateBuckets_.emplace(
                peerAddress,
                PeerRateBucket{
                    .expiresAt = expiresAt,
                    .attempts = 1,
                    .generation = generation,
                });
            peerRateExpiries_.push_back(PeerRateExpiry{
                .expiresAt = expiresAt,
                .peerAddress = peerAddress,
                .generation = generation,
            });
        } else {
            if (bucket->second.attempts >=
                admissionOptions_.maxConnectionAttemptsPerPeerPerWindow) {
                rejectedPerPeerRateLimit_.fetch_add(
                    1, std::memory_order_relaxed);
                emitAdmissionMetric(
                    TcpServerAdmissionEvent::RejectedPerPeerRateLimit,
                    peerAddress);
                return false;
            }
            ++bucket->second.attempts;
        }
    }

    if (admissionOptions_.maxConnections > 0 &&
        connections_.size() >= admissionOptions_.maxConnections) {
        rejectedConnectionLimit_.fetch_add(1, std::memory_order_relaxed);
        emitAdmissionMetric(
            TcpServerAdmissionEvent::RejectedConnectionLimit,
            peerAddress);
        return false;
    }

    const auto peerCount = activeConnectionsByPeer_.find(peerAddress);
    const std::size_t activeForPeer =
        peerCount == activeConnectionsByPeer_.end() ? 0 : peerCount->second;
    if (admissionOptions_.maxConnectionsPerPeer > 0 &&
        activeForPeer >= admissionOptions_.maxConnectionsPerPeer) {
        rejectedPerPeerLimit_.fetch_add(1, std::memory_order_relaxed);
        emitAdmissionMetric(
            TcpServerAdmissionEvent::RejectedPerPeerLimit,
            peerAddress);
        return false;
    }

    return true;
}

void TcpServer::trackAcceptedConnection(
    const TcpConnectionPtr& connection,
    const std::string& peerAddress,
    DeadlineKey deadlineKey) {
    loop_->assertInLoopThread();
    const std::string& connectionName = connection->name();
    const auto [peerByConnection, insertedConnectionPeer] =
        peerByConnection_.emplace(connectionName, peerAddress);
    if (!insertedConnectionPeer) {
        throw std::logic_error(
            "TcpServer connection admission identity already exists");
    }
    decltype(activeConnectionsByPeer_)::iterator peerCount;
    try {
        peerCount =
            activeConnectionsByPeer_.try_emplace(peerAddress, 0).first;
    } catch (...) {
        peerByConnection_.erase(peerByConnection);
        throw;
    }
    ++peerCount->second;

    try {
        if (admissionOptions_.unauthenticatedTimeout >
            std::chrono::milliseconds::zero()) {
            ensureAuthenticationDeadlineDriver();
            const auto token = authenticationDeadlineQueue_->schedule(
                deadlineKey,
                gamenet::base::now() +
                    admissionOptions_.unauthenticatedTimeout);
            try {
                authenticationDeadlines_[connectionName] = token;
            } catch (...) {
                (void)authenticationDeadlineQueue_->cancel(token);
                throw;
            }
        }
    } catch (...) {
        if (peerCount->second <= 1) {
            activeConnectionsByPeer_.erase(peerCount);
        } else {
            --peerCount->second;
        }
        peerByConnection_.erase(peerByConnection);
        throw;
    }

    activeAdmissionConnections_.fetch_add(1, std::memory_order_relaxed);
}

void TcpServer::ensureAuthenticationDeadlineDriver() {
    loop_->assertInLoopThread();
    if (authenticationDeadlineQueue_) {
        return;
    }

    authenticationDeadlineQueue_ = std::make_unique<DeadlineQueue>(
        loop_,
        DeadlineQueueOptions{
            .resolution =
                admissionOptions_.authenticationDeadlineResolution,
            .maxExpiredPerAdvance =
                admissionOptions_.maxAuthenticationTimeoutsPerAdvance,
        });
    std::weak_ptr<void> lifetime = lifetimeToken_;
    authenticationDeadlineDriver_ = loop_->runEvery(
        admissionOptions_.authenticationDeadlineResolution,
        [this, lifetime] {
            if (lifetime.lock()) {
                driveAuthenticationDeadlines();
            }
        },
        RepeatingTimerOptions{
            .mode = RepeatingTimerMode::FixedRate,
            .maxCatchUpCallbacks = 0,
        });
}

void TcpServer::driveAuthenticationDeadlines() {
    loop_->assertInLoopThread();
    if (!authenticationDeadlineQueue_) {
        return;
    }

    const auto now = gamenet::base::now();
    auto ready = authenticationDeadlineQueue_->advance(now);
    for (const auto& expiration : ready.expired) {
        const std::string connectionName =
            name_ + "#" + std::to_string(expiration.token.key);
        const auto deadline =
            authenticationDeadlines_.find(connectionName);
        if (deadline == authenticationDeadlines_.end() ||
            deadline->second != expiration.token) {
            continue;
        }
        authenticationDeadlines_.erase(deadline);

        const auto current = connections_.find(connectionName);
        if (current == connections_.end()) {
            continue;
        }
        const auto peer = peerByConnection_.find(connectionName);
        const std::string peerAddress =
            peer == peerByConnection_.end()
            ? std::string{}
            : peer->second;

        // The metric may unblock a worker or re-enter stop. Record the
        // decision first, while a pending owner still has a rollback record.
        const bool cancelled = current->second->cancelPendingEstablishment();
        authenticationTimeouts_.fetch_add(1, std::memory_order_relaxed);
        emitAdmissionMetric(
            TcpServerAdmissionEvent::AuthenticationTimedOut,
            peerAddress,
            connectionName);
        if (!cancelled) {
            // The observer may have retired the target and released its
            // final owner. Names are unique within this server.
            const auto remaining = connections_.find(connectionName);
            if (remaining != connections_.end()) {
                remaining->second->forceClose();
            }
        }
    }

    if (!ready.readyRemaining ||
        authenticationDeadlineContinuation_.valid() ||
        !authenticationDeadlineQueue_) {
        return;
    }
    std::weak_ptr<void> lifetime = lifetimeToken_;
    authenticationDeadlineContinuation_ = loop_->runAfter(
        EventLoop::TimerDuration::zero(),
        [this, lifetime] {
            if (lifetime.lock()) {
                authenticationDeadlineContinuation_ = {};
                driveAuthenticationDeadlines();
            }
        });
}

void TcpServer::markConnectionAuthenticatedInLoop(
    const std::string& name, const std::weak_ptr<TcpConnection>& identity) {
    loop_->assertInLoopThread();
    const auto current = connections_.find(name);
    if (current == connections_.end() ||
        identity.owner_before(current->second) ||
        current->second.owner_before(identity)) {
        return;
    }

    const auto deadline = authenticationDeadlines_.find(name);
    if (deadline == authenticationDeadlines_.end()) {
        return;
    }
    if (authenticationDeadlineQueue_) {
        (void)authenticationDeadlineQueue_->cancel(deadline->second);
    }
    authenticationDeadlines_.erase(deadline);

    authenticatedConnections_.fetch_add(1, std::memory_order_relaxed);
    const auto peer = peerByConnection_.find(name);
    emitAdmissionMetric(
        TcpServerAdmissionEvent::Authenticated,
        peer == peerByConnection_.end() ? std::string{} : peer->second,
        name);
}

void TcpServer::releaseConnectionAdmission(
    const std::string& connectionName) {
    loop_->assertInLoopThread();
    const auto deadline = authenticationDeadlines_.find(connectionName);
    if (deadline != authenticationDeadlines_.end()) {
        if (authenticationDeadlineQueue_) {
            (void)authenticationDeadlineQueue_->cancel(deadline->second);
        }
        authenticationDeadlines_.erase(deadline);
    }

    const auto peer = peerByConnection_.find(connectionName);
    if (peer == peerByConnection_.end()) {
        return;
    }
    const auto peerCount = activeConnectionsByPeer_.find(peer->second);
    if (peerCount != activeConnectionsByPeer_.end()) {
        if (peerCount->second <= 1) {
            activeConnectionsByPeer_.erase(peerCount);
        } else {
            --peerCount->second;
        }
    }
    peerByConnection_.erase(peer);
    activeAdmissionConnections_.fetch_sub(1, std::memory_order_relaxed);
}

void TcpServer::clearConnectionAdmission() {
    loop_->assertInLoopThread();
    // Public cancellation can already be sealed. Retire even timers that
    // TimerQueue extracted into the currently dispatching batch.
    detail::EventLoopLifecycleRegistry::retireTimer(*loop_, authenticationDeadlineDriver_);
    detail::EventLoopLifecycleRegistry::retireTimer(*loop_, authenticationDeadlineContinuation_);
    if (authenticationDeadlineQueue_) {
        authenticationDeadlineQueue_->clear();
        authenticationDeadlineQueue_.reset();
    }
    authenticationDeadlines_.clear();
    peerByConnection_.clear();
    activeConnectionsByPeer_.clear();
    peerRateBuckets_.clear();
    peerRateExpiries_.clear();
    activeAdmissionConnections_.store(0, std::memory_order_relaxed);
}

void TcpServer::emitAdmissionMetric(
    TcpServerAdmissionEvent event,
    const std::string& peerAddress,
    const std::string& connectionName) noexcept {
    if (!admissionMetricCallback_) {
        return;
    }

    std::size_t activePeerConnections = 0;
    const auto peer = activeConnectionsByPeer_.find(peerAddress);
    if (peer != activeConnectionsByPeer_.end()) {
        activePeerConnections = peer->second;
    }
    try {
        admissionMetricCallback_(TcpServerAdmissionMetric{
            .event = event,
            .peerAddress = peerAddress,
            .connectionName = connectionName,
            .activeConnections = connections_.size(),
            .activePeerConnections = activePeerConnections,
        });
    } catch (const std::exception& error) {
        LOG_ERROR << "TcpServer admission metric callback threw: "
                  << error.what();
    } catch (...) {
        LOG_ERROR << "TcpServer admission metric callback threw a non-standard exception";
    }
}

void TcpServer::newConnection(SocketFd sockfd, const InetAddress& peerAddr) {
    loop_->assertInLoopThread();
    Socket pendingSocket(sockfd);
    if (stopped_) {
        return;
    }

    const std::string peerAddress = peerAddr.toIp();
    if (!admitPeer(peerAddress)) {
        return;
    }

    EventLoop* ioLoop = threadPool_->selectLoop(peerAddress);
    const auto budget = loopOutputBudgets_.find(ioLoop);
    if (budget == loopOutputBudgets_.end()) {
        LOG_FATAL
            << "TcpServer selected an EventLoop without an output-memory budget";
    }
    auto loopOutputBudget = budget->second;
    if (nextConnId_ == std::numeric_limits<std::uint64_t>::max()) {
        LOG_ERROR << "TcpServer connection identity space exhausted";
        return;
    }
    const DeadlineKey connectionDeadlineKey = nextConnId_++;
    const std::string connName =
        name_ + "#" + std::to_string(connectionDeadlineKey);
    sockaddr_storage localStorage{};
    if (!sockets::tryGetLocalAddr(pendingSocket.fd(), &localStorage)) {
        const int error = sockets::lastError();
        AcceptorErrorAction action = AcceptorErrorAction::Retry;
        if (acceptErrorCallback_) {
            try {
                action = acceptErrorCallback_(AcceptorError{
                    .stage = AcceptorErrorStage::AcceptedSocketSetup,
                    .errorCode = error,
                });
            } catch (const std::exception& callbackError) {
                LOG_ERROR << "TcpServer accept error callback threw: "
                          << callbackError.what();
                action = AcceptorErrorAction::Stop;
            } catch (...) {
                LOG_ERROR << "TcpServer accept error callback threw a non-standard exception";
                action = AcceptorErrorAction::Stop;
            }
        }
        if (action == AcceptorErrorAction::Stop) {
            stopInLoop();
        }
        return;
    }
    const InetAddress localAddr(localStorage);
    std::shared_ptr<WorkerStopParticipant> participant;
    for (const auto& candidate : workerStopParticipants_) {
        if (candidate && candidate->loop == ioLoop) {
            participant = candidate;
            break;
        }
    }
    auto armEstablishmentRollback = [&] {
        std::shared_ptr<WorkerStopParticipant::EstablishmentRollback>
            rollback;
        if (!participant) {
            return rollback;
        }
        rollback = std::make_shared<
            WorkerStopParticipant::EstablishmentRollback>();
        {
            std::lock_guard lock(participant->mutex);
            const auto maxEstablishmentRollbacks =
                detail::EventLoopLifecycleRegistry::
                    normalPendingFunctorCapacity(*participant->loop);
            if (participant->establishmentRollbacks.size() >=
                maxEstablishmentRollbacks) {
                rollback.reset();
                return rollback;
            }
            participant->establishmentRollbacks.push_back(rollback);
        }
        if (participant->source.signal() == PostResult::Accepted) {
            return rollback;
        }

        // No TcpConnection exists yet, so a rejected lifecycle obligation
        // leaves the local Socket guard as the sole fd owner.
        std::lock_guard lock(participant->mutex);
        const auto found = std::find(
            participant->establishmentRollbacks.begin(),
            participant->establishmentRollbacks.end(),
            rollback);
        if (found != participant->establishmentRollbacks.end()) {
            participant->establishmentRollbacks.erase(found);
        }
        rollback.reset();
        return rollback;
    };
    auto establishmentRollback =
        armEstablishmentRollback();
    if (!establishmentRollback) {
        LOG_ERROR
            << "TcpServer rejected connection before construction because "
               "the selected owner lifecycle is unavailable";
        return;
    }

    TcpConnectionPtr connection;
    bool mapInserted = false;
    bool loadRecorded = false;
    bool admissionTracked = false;

    auto rollbackProvisionalState = [&] {
        if (mapInserted) {
            connections_.erase(connName);
            mapInserted = false;
        }
        if (loadRecorded) {
            threadPool_->recordConnectionClosed(ioLoop);
            loadRecorded = false;
        }
        if (admissionTracked) {
            releaseConnectionAdmission(connName);
            admissionTracked = false;
        }
        connection.reset();
        resolveEstablishmentRollback(
            participant,
            establishmentRollback,
            true);
    };

    try {
        {
            std::lock_guard lock(participant->mutex);
            // Acquire the rollback synchronization boundary before any
            // connection-side fd claim. Constructor failure leaves
            // pendingSocket as the sole owner; success stores the owner-loop
            // rollback reference and releases the base guard without an
            // intervening throwing operation.
            connection = std::make_shared<TcpConnection>(
                ioLoop,
                connName,
                pendingSocket.fd(),
                localAddr,
                peerAddr);
            establishmentRollback->connection = connection;
            (void)pendingSocket.releaseFd();
        }

        const auto [connectionEntry, inserted] =
            connections_.emplace(connName, connection);
        (void)connectionEntry;
        if (!inserted) {
            throw std::logic_error(
                "TcpServer connection identity already exists");
        }
        mapInserted = true;
        threadPool_->recordConnectionOpened(ioLoop);
        loadRecorded = true;
        trackAcceptedConnection(
            connection,
            peerAddress,
            connectionDeadlineKey);
        admissionTracked = true;

        EventLoop::Functor establish =
            [connection,
             participant,
             establishmentRollback,
             connectionCallback = connectionCallback_,
             messageCallback = messageCallback_,
             highWaterMarkCallback = highWaterMarkCallback_,
             writeCompleteCallback = writeCompleteCallback_,
             closeInfoCallback = closeInfoCallback_,
             callbackExceptionHandler = callbackExceptionHandler_,
             backpressureOptions = backpressureOptions_,
             loopOutputBudget = std::move(loopOutputBudget),
             serverOutputBudget = serverOutputBudget_,
             globalOutputBudget = outputMemoryOptions_.global,
              highWaterMark = highWaterMark_]() mutable {
                try {
                    connection->setBackpressureOptions(backpressureOptions);
                    connection->setOutputMemoryBudgets(
                        std::move(loopOutputBudget),
                        std::move(serverOutputBudget),
                        std::move(globalOutputBudget));
                    connection->setConnectionCallback(
                        std::move(connectionCallback));
                    connection->setMessageCallback(std::move(messageCallback));
                    if (highWaterMarkCallback && highWaterMark > 0) {
                        connection->setHighWaterMarkCallback(
                            std::move(highWaterMarkCallback),
                            highWaterMark);
                    }
                    connection->setWriteCompleteCallback(
                        std::move(writeCompleteCallback));
                    connection->setCloseInfoCallback(
                        std::move(closeInfoCallback));
                    connection->setCallbackExceptionHandler(
                        std::move(callbackExceptionHandler));
                    if (!participant->establishOnOwner(connection)) {
                        rollbackOwnerEstablishmentFailure(
                            participant, establishmentRollback, connection);
                        return;
                    }
                    resolveEstablishmentRollback(
                        participant,
                        establishmentRollback,
                        false);
                } catch (...) {
                    try {
                        throw;
                    } catch (const std::exception& error) {
                        LOG_ERROR
                            << "TcpServer owner-loop establishment failed: "
                            << error.what();
                    } catch (...) {
                        LOG_ERROR
                            << "TcpServer owner-loop establishment failed "
                               "with a non-standard exception";
                    }
                    rollbackOwnerEstablishmentFailure(
                        participant,
                        establishmentRollback,
                        connection);
                }
            };

        {
            std::lock_guard lock(participant->mutex);
            using Resolution = decltype(
                establishmentRollback->resolution);
            if (establishmentRollback->resolution != Resolution::Arming) {
                throw std::logic_error(
                    "TcpServer establishment rollback was resolved before "
                    "queue admission");
            }
            establishmentRollback->resolution =
                Resolution::AwaitingOwnerEstablishment;
        }

        const PostResult establishmentResult =
            ioLoop->executor().post(std::move(establish));
        if (establishmentResult != PostResult::Accepted) {
            LOG_ERROR
                << "TcpServer rejected connection establishment with result "
                << static_cast<int>(establishmentResult);
            rollbackProvisionalState();
            return;
        }

        // Accepted observers can synchronously drain the map and hand the
        // last reference back to a worker before this stack unwinds.
        connection.reset();
        establishmentRollback.reset();
        acceptedConnections_.fetch_add(1, std::memory_order_relaxed);
        emitAdmissionMetric(
            TcpServerAdmissionEvent::Accepted,
            peerAddress,
            connName);
    } catch (const std::exception& error) {
        LOG_ERROR << "TcpServer failed connection establishment setup: "
                  << error.what();
        rollbackProvisionalState();
    } catch (...) {
        LOG_ERROR
            << "TcpServer failed connection establishment setup with a "
               "non-standard exception";
        rollbackProvisionalState();
    }
}

void TcpServer::releaseClosedConnectionsInLoop(
    const std::shared_ptr<WorkerStopParticipant>& participant) {
    loop_->assertInLoopThread();
    WorkerStopParticipant::Entries batch;
    {
        std::lock_guard lock(participant->mutex);
        if (participant->generation != 0) {
            return;  // aggregate owns all remaining map entries
        }
        batch.splice(batch.end(), participant->closed);
    }
    if (batch.empty()) {
        return;
    }
    for (const auto& connection : batch) {
        const auto current = connections_.find(connection->name());
        if (current != connections_.end() && current->second == connection) {
            connections_.erase(current);
            threadPool_->recordConnectionClosed(connection->getLoop());
            releaseConnectionAdmission(connection->name());
        }
    }
    // A worker retains the last server reference until base release. In
    // zero-worker mode this frame already executes on the right owner.
    if (participant->loop != loop_) {
        {
            std::lock_guard lock(participant->mutex);
            participant->released.splice(participant->released.end(), batch);
        }
        (void)participant->source.signal();
    }
}

void TcpServer::retireConnectionsInLoop() {
    loop_->assertInLoopThread();
    clearConnectionAdmission();
    for (const auto& [name, connection] : connections_) {
        (void)name;
        (void)connection->cancelPendingEstablishment();
        threadPool_->recordConnectionClosed(connection->getLoop());
    }
    connections_.clear();

    // No further base turn is available during destruction. Publish the
    // release first, then let each owner finish without calling the server.
    for (const auto& participant : workerStopParticipants_) {
        {
            std::lock_guard lock(participant->mutex);
            if (participant->ackReported) {
                continue;  // aggregate stop may already have joined this loop
            }
            participant->command = WorkerStopParticipant::Command::Retire;
        }
        if (participant->loop == loop_) {
            (void)drainEstablishmentRollbacks(participant);
            participant->retireOnOwner();
        } else {
            // Commit before pool stop seals admission. An active disconnect
            // callback can itself be waiting to observe worker quiescence.
            // quit drains this signal and IOCP cancellations before join.
            (void)participant->source.signal();
        }
    }
}

}  // namespace gamenet::net
