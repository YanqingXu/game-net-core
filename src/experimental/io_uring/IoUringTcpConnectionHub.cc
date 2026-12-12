// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "gamenet/experimental/io_uring/IoUringTcpConnectionHub.h"

#include "gamenet/core/net/EventLoop.h"
#include "gamenet/core/net/Socket.h"
#include "gamenet/core/net/SocketsOps.h"

#include "core/net/detail/EventLoopLifecycleRegistry.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <deque>
#include <exception>
#include <limits>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <utility>
#include <vector>

namespace gamenet::experimental::io_uring {

namespace {

IoUringTcpConnectionHubOptions validateOptions(
    gamenet::net::EventLoop* ownerLoop,
    IoUringTcpConnectionHubOptions options) {
    const auto connections = options.maxConnections;
    const auto maxSize = (std::numeric_limits<std::size_t>::max)();
    const bool operationCountOverflows = connections > maxSize / 2U;
    const bool receiveBudgetOverflows =
        connections != 0 && options.maxReceiveBytes > maxSize / connections;
    const bool perConnectionEngineBudgetOverflows =
        options.maxReceiveBytes >
        maxSize - options.maxSendBytesPerOperation;
    const auto perConnectionEngineBudget = perConnectionEngineBudgetOverflows
        ? maxSize
        : options.maxReceiveBytes + options.maxSendBytesPerOperation;
    const bool aggregateEngineBudgetOverflows =
        connections != 0 &&
        perConnectionEngineBudget > maxSize / connections;

    if (ownerLoop == nullptr || connections < 2 ||
        connections > (std::numeric_limits<std::uint32_t>::max)() ||
        options.maxTotalPendingSendBytes == 0 ||
        options.maxReceiveBytes == 0 ||
        options.maxSendBytesPerOperation == 0 ||
        options.maxPendingSendBytesPerConnection == 0 ||
        options.maxPendingSendSegmentsPerConnection == 0 ||
        options.maxPendingAccepts == 0 ||
        options.maxPendingAccepts > options.pump.engine.maxOperations ||
        options.maxSendBytesPerOperation >
            options.maxPendingSendBytesPerConnection ||
        options.maxReceiveBytes > options.pump.engine.maxBytesPerOperation ||
        options.maxSendBytesPerOperation >
            options.pump.engine.maxBytesPerOperation ||
        operationCountOverflows ||
        options.pump.engine.maxOperations < connections * 2U ||
        receiveBudgetOverflows || perConnectionEngineBudgetOverflows ||
        aggregateEngineBudgetOverflows ||
        options.pump.engine.maxOwnedBytes <
            perConnectionEngineBudget * connections) {
        throw std::invalid_argument(
            "IoUringTcpConnectionHub requires finite connection, Accept, Recv/Send, and aggregate budgets");
    }
    return options;
}

bool isListeningSocket(gamenet::net::SocketFd socket) noexcept {
    if (!gamenet::net::sockets::isValid(socket)) return false;
    int accepting = 0;
    socklen_t length = sizeof(accepting);
    return ::getsockopt(
               socket,
               SOL_SOCKET,
               SO_ACCEPTCONN,
               &accepting,
               &length) == 0 &&
        accepting != 0;
}

bool isTransientAcceptError(int error) noexcept {
    return error == EINTR || error == ECONNABORTED || error == EPROTO;
}

std::uint32_t nextGeneration(std::uint32_t current) noexcept {
    ++current;
    if (current == 0) ++current;
    return current;
}

bool sameOperation(
    IoUringOperationIdentity left,
    IoUringOperationIdentity right) noexcept {
    return left == right;
}

}  // namespace

class IoUringTcpConnectionHubImpl final {
private:
    enum class ListenerPhase : std::uint8_t {
        Running,
        Closing,
        Closed,
    };

    enum class ConnectPhase : std::uint8_t {
        Running,
        Closing,
        Closed,
    };

    struct Listener {
        Listener(
            gamenet::net::SocketFd socketFd,
            IoUringTcpConnectionHub::AcceptedConnectionFactory factoryValue,
            IoUringTcpConnectionHub::AcceptedSocketConsumer consumerValue,
            IoUringTcpConnectionHub::ListenerStoppedConsumer stoppedValue,
            std::size_t acceptDepth)
            : socket(socketFd),
              factory(std::move(factoryValue)),
              socketConsumer(std::move(consumerValue)),
              stoppedConsumer(std::move(stoppedValue)),
              stopFuture(stopPromise.get_future().share()) {
            acceptIdentities.reserve(acceptDepth);
        }

        gamenet::net::Socket socket;
        IoUringTcpConnectionHub::AcceptedConnectionFactory factory;
        IoUringTcpConnectionHub::AcceptedSocketConsumer socketConsumer;
        IoUringTcpConnectionHub::ListenerStoppedConsumer stoppedConsumer;
        std::promise<IoUringTcpHubListenerStopSummary> stopPromise;
        std::shared_future<IoUringTcpHubListenerStopSummary> stopFuture;
        std::vector<IoUringOperationIdentity> acceptIdentities;
        IoUringTcpHubListenerMetrics metrics{};
        IoUringTcpHubListenerCloseReason closeReason{
            IoUringTcpHubListenerCloseReason::Explicit};
        int closeNativeError{};
        ListenerPhase phase{ListenerPhase::Running};
        bool retryAcceptSubmission{false};
        bool retryAcceptCancellation{false};
        bool stopPublished{false};
    };

    struct ConnectAttempt {
        ConnectAttempt(
            gamenet::net::SocketFd socketFd,
            IoUringTcpConnectionHub::AcceptedConnectionFactory factoryValue,
            IoUringTcpConnectionHub::ConnectStoppedConsumer stoppedValue)
            : socket(socketFd),
              factory(std::move(factoryValue)),
              stoppedConsumer(std::move(stoppedValue)),
              stopFuture(stopPromise.get_future().share()),
              lease(std::make_shared<int>(0)) {}

        gamenet::net::Socket socket;
        IoUringTcpConnectionHub::AcceptedConnectionFactory factory;
        IoUringTcpConnectionHub::ConnectStoppedConsumer stoppedConsumer;
        std::promise<IoUringTcpHubConnectStopSummary> stopPromise;
        std::shared_future<IoUringTcpHubConnectStopSummary> stopFuture;
        std::shared_ptr<void> lease;
        IoUringOperationIdentity operation{};
        IoUringTcpHubConnectMetrics metrics{};
        IoUringTcpHubConnectCloseReason closeReason{
            IoUringTcpHubConnectCloseReason::Explicit};
        IoUringTcpHubAddResult connectionResult{
            IoUringTcpHubAddResult::RejectedInvalid};
        IoUringTcpConnectionIdentity connectionIdentity{};
        int closeNativeError{};
        ConnectPhase phase{ConnectPhase::Running};
        bool retryCancellation{false};
        bool socketTransferred{false};
        bool stopPublished{false};
    };

public:
    using Identity = IoUringTcpConnectionIdentity;
    using ConnectionMetrics = IoUringTcpConnectionHubConnectionMetrics;

    IoUringTcpConnectionHubImpl(
        gamenet::net::EventLoop* ownerLoop,
        IoUringTcpConnectionHubOptions options,
        IoUringTcpConnectionHub::StoppedConsumer stoppedConsumer)
        : ownerLoop_(ownerLoop),
          options_(validateOptions(ownerLoop, options)),
          stoppedConsumer_(std::move(stoppedConsumer)),
          stopFuture_(stopPromise_.get_future().share()),
          slots_(options_.maxConnections),
          operationRoutes_(options_.pump.engine.maxOperations) {
        ownerLoop_->assertInLoopThread();
    }

    void initialize() {
        assertOwner();
        maintenanceSource_ =
            gamenet::net::detail::EventLoopLifecycleRegistry::attach(
                *ownerLoop_,
                [this] { driveMaintenance(); });
        maintenanceAttached_ = true;
        try {
            pump_ = std::make_unique<IoUringEventLoopPump>(
                ownerLoop_,
                options_.pump,
                [this](IoUringCompletionNotice& notice) {
                    handleNotice(notice);
                },
                [this](const IoUringEventLoopPumpStopSummary& summary) {
                    handlePumpStopped(summary);
                });
        } catch (...) {
            detachMaintenanceNoThrow();
            throw;
        }
    }

    ~IoUringTcpConnectionHubImpl() {
        if (!pump_) return;
        if (!ownerLoop_->isInLoopThread() ||
            phase_ != IoUringTcpHubPhase::Stopped ||
            stopFuture_.wait_for(std::chrono::milliseconds::zero()) !=
                std::future_status::ready ||
            !pump_->stopped() || maintenanceAttached_) {
            std::terminate();
        }
        pump_.reset();
    }

    IoUringTcpConnectionHubAddOutcome addConnection(
        gamenet::net::SocketFd establishedSocket,
        IoUringTcpConnectionHub::MessageConsumer messageConsumer,
        IoUringTcpConnectionHub::CloseConsumer closeConsumer,
        IoUringTcpConnectionHub::OutputProgressConsumer
            outputProgressConsumer) {
        gamenet::net::Socket transferred(establishedSocket);
        assertOwner();
        if (!gamenet::net::sockets::isValid(establishedSocket) ||
            !messageConsumer) {
            return {.result = IoUringTcpHubAddResult::RejectedInvalid};
        }
        if (phase_ == IoUringTcpHubPhase::Quiescing) {
            return {.result = IoUringTcpHubAddResult::RejectedQuiescing};
        }
        if (phase_ == IoUringTcpHubPhase::Stopped) {
            return {.result = IoUringTcpHubAddResult::RejectedShutdown};
        }

        std::size_t slotIndex = slots_.size();
        for (std::size_t index = 0; index < slots_.size(); ++index) {
            if (!slots_[index].route) {
                slotIndex = index;
                break;
            }
        }
        if (slotIndex == slots_.size()) {
            return {.result = IoUringTcpHubAddResult::ConnectionLimit};
        }

        auto& slot = slots_[slotIndex];
        slot.generation = nextGeneration(slot.generation);
        const Identity identity{
            .slot = static_cast<std::uint32_t>(slotIndex),
            .generation = slot.generation,
        };
        slot.route = std::make_unique<Route>(
            identity,
            transferred.releaseFd(),
            std::move(messageConsumer),
            std::move(closeConsumer),
            std::move(outputProgressConsumer));
        auto future = slot.route->stopFuture;

        const auto receiveResult = submitReceive(*slot.route);
        if (receiveResult != IoUringSubmissionResult::Accepted) {
            ++metrics_.engineRejections;
            slot.route->socket.close();
            slot.route.reset();
            if (receiveResult == IoUringSubmissionResult::RejectedQuiescing) {
                (void)beginHubStop(
                    IoUringTcpHubCloseReason::EventLoopQuiescing);
                return {.result = IoUringTcpHubAddResult::RejectedQuiescing};
            }
            if (receiveResult == IoUringSubmissionResult::RejectedShutdown) {
                return {.result = IoUringTcpHubAddResult::RejectedShutdown};
            }
            return {.result = IoUringTcpHubAddResult::EngineRejected};
        }

        ++metrics_.connectionsAccepted;
        ++metrics_.activeConnections;
        metrics_.maxActiveConnections = (std::max)(
            metrics_.maxActiveConnections,
            metrics_.activeConnections);
        return {
            .result = IoUringTcpHubAddResult::Accepted,
            .identity = identity,
            .stopFuture = std::move(future),
        };
    }

    IoUringTcpHubListenOutcome listen(
        gamenet::net::SocketFd listeningSocket,
        IoUringTcpConnectionHub::AcceptedConnectionFactory factory,
        IoUringTcpConnectionHub::ListenerStoppedConsumer stoppedConsumer) {
        return listenImpl(
            listeningSocket,
            std::move(factory),
            {},
            std::move(stoppedConsumer));
    }

    IoUringTcpHubListenOutcome listenAndHandoff(
        gamenet::net::SocketFd listeningSocket,
        IoUringTcpConnectionHub::AcceptedSocketConsumer consumer,
        IoUringTcpConnectionHub::ListenerStoppedConsumer stoppedConsumer) {
        return listenImpl(
            listeningSocket,
            {},
            std::move(consumer),
            std::move(stoppedConsumer));
    }

    IoUringTcpHubListenOutcome listenImpl(
        gamenet::net::SocketFd listeningSocket,
        IoUringTcpConnectionHub::AcceptedConnectionFactory factory,
        IoUringTcpConnectionHub::AcceptedSocketConsumer consumer,
        IoUringTcpConnectionHub::ListenerStoppedConsumer stoppedConsumer) {
        gamenet::net::Socket transferred(listeningSocket);
        assertOwner();
        if (!isListeningSocket(listeningSocket) ||
            (static_cast<bool>(factory) == static_cast<bool>(consumer))) {
            return {.result = IoUringTcpHubListenResult::RejectedInvalid};
        }
        if (phase_ == IoUringTcpHubPhase::Quiescing) {
            return {.result = IoUringTcpHubListenResult::RejectedQuiescing};
        }
        if (phase_ == IoUringTcpHubPhase::Stopped) {
            return {.result = IoUringTcpHubListenResult::RejectedShutdown};
        }
        if (listener_ &&
            (listener_->phase != ListenerPhase::Closed || consumerDepth_ != 0)) {
            return {.result = IoUringTcpHubListenResult::AlreadyListening};
        }
        if (listener_) listener_.reset();

        listener_ = std::make_unique<Listener>(
            transferred.releaseFd(),
            std::move(factory),
            std::move(consumer),
            std::move(stoppedConsumer),
            options_.maxPendingAccepts);
        auto future = listener_->stopFuture;
        const auto armResult = armAcceptWindow();
        if (!listener_->acceptIdentities.empty()) {
            if (armResult != IoUringSubmissionResult::Accepted) {
                listener_->retryAcceptSubmission = true;
                signalMaintenance();
            }
            return {
                .result = IoUringTcpHubListenResult::Accepted,
                .stopFuture = std::move(future),
            };
        }

        auto result = IoUringTcpHubListenResult::EngineRejected;
        auto reason = IoUringTcpHubListenerCloseReason::EngineRejected;
        if (armResult == IoUringSubmissionResult::RejectedQuiescing) {
            result = IoUringTcpHubListenResult::RejectedQuiescing;
            reason = IoUringTcpHubListenerCloseReason::EventLoopQuiescing;
        } else if (armResult == IoUringSubmissionResult::RejectedShutdown) {
            result = IoUringTcpHubListenResult::RejectedShutdown;
            reason = IoUringTcpHubListenerCloseReason::EventLoopQuiescing;
        } else if (armResult == IoUringSubmissionResult::RejectedInvalid) {
            result = IoUringTcpHubListenResult::RejectedInvalid;
        }
        (void)beginListenerStop(reason, 0, false);
        return {.result = result, .stopFuture = std::move(future)};
    }

    IoUringTcpHubConnectOutcome connect(
        gamenet::net::SocketFd socket,
        const gamenet::net::InetAddress& peer,
        IoUringTcpConnectionHub::AcceptedConnectionFactory factory,
        IoUringTcpConnectionHub::ConnectStoppedConsumer stoppedConsumer) {
        gamenet::net::Socket transferred(socket);
        assertOwner();
        if (!gamenet::net::sockets::isValid(socket) || !factory ||
            (peer.family() != AF_INET && peer.family() != AF_INET6)) {
            return {.result = IoUringTcpHubConnectResult::RejectedInvalid};
        }
        if (phase_ == IoUringTcpHubPhase::Quiescing) {
            return {.result = IoUringTcpHubConnectResult::RejectedQuiescing};
        }
        if (phase_ == IoUringTcpHubPhase::Stopped) {
            return {.result = IoUringTcpHubConnectResult::RejectedShutdown};
        }
        if (connector_ &&
            (connector_->phase != ConnectPhase::Closed ||
             consumerDepth_ != 0)) {
            return {.result = IoUringTcpHubConnectResult::AlreadyConnecting};
        }
        if (connector_) connector_.reset();
        lastConnectOperation_ = {};

        connector_ = std::make_unique<ConnectAttempt>(
            transferred.releaseFd(),
            std::move(factory),
            std::move(stoppedConsumer));
        auto future = connector_->stopFuture;
        const auto outcome = pump_->enqueueConnect(
            connector_->socket.fd(), peer, connector_->lease);
        if (outcome.result == IoUringSubmissionResult::Accepted &&
            bindConnectOperation(outcome.identity)) {
            connector_->operation = outcome.identity;
            lastConnectOperation_ = outcome.identity;
            ++connector_->metrics.submissions;
            connector_->metrics.activeAttempts = 1;
            connector_->metrics.maxActiveAttempts = 1;
            return {
                .result = IoUringTcpHubConnectResult::Accepted,
                .operation = outcome.identity,
                .stopFuture = std::move(future),
            };
        }

        ++metrics_.engineRejections;
        if (outcome.result == IoUringSubmissionResult::Accepted) {
            (void)pump_->cancel(outcome.identity);
            connector_->operation = outcome.identity;
            lastConnectOperation_ = outcome.identity;
            connector_->metrics.activeAttempts = 1;
            (void)beginConnectStop(
                IoUringTcpHubConnectCloseReason::EngineRejected,
                0,
                true);
            return {
                .result = IoUringTcpHubConnectResult::EngineRejected,
                .operation = outcome.identity,
                .stopFuture = std::move(future),
            };
        }

        auto result = IoUringTcpHubConnectResult::EngineRejected;
        auto reason = IoUringTcpHubConnectCloseReason::EngineRejected;
        if (outcome.result == IoUringSubmissionResult::RejectedQuiescing) {
            result = IoUringTcpHubConnectResult::RejectedQuiescing;
            reason = IoUringTcpHubConnectCloseReason::EventLoopQuiescing;
        } else if (outcome.result ==
                   IoUringSubmissionResult::RejectedShutdown) {
            result = IoUringTcpHubConnectResult::RejectedShutdown;
            reason = IoUringTcpHubConnectCloseReason::EventLoopQuiescing;
        } else if (outcome.result == IoUringSubmissionResult::RejectedInvalid) {
            result = IoUringTcpHubConnectResult::RejectedInvalid;
        }
        (void)beginConnectStop(reason, 0, false);
        return {.result = result, .stopFuture = std::move(future)};
    }

    bool cancelConnect(
        IoUringOperationIdentity operation,
        IoUringTcpHubConnectCloseReason reason) {
        assertOwner();
        if (!connector_ || connector_->phase != ConnectPhase::Running ||
            !sameOperation(connector_->operation, operation)) {
            return false;
        }
        return beginConnectStop(reason, 0, true);
    }

    bool stopListening() {
        assertOwner();
        return beginListenerStop(
            IoUringTcpHubListenerCloseReason::Explicit,
            0,
            true);
    }

    bool listening() const {
        assertOwnerObservation();
        return listener_ && listener_->phase == ListenerPhase::Running;
    }

    IoUringTcpHubListenerMetrics listenerMetrics() const {
        assertOwnerObservation();
        if (listener_) return listenerMetricsSnapshot(*listener_);
        return lastListenerSummary_
            ? lastListenerSummary_->listener
            : IoUringTcpHubListenerMetrics{};
    }

    IoUringTcpHubSendResult send(Identity identity, std::string_view payload) {
        assertOwner();
        auto* route = findRoute(identity, true);
        if (route == nullptr) return IoUringTcpHubSendResult::StaleConnection;
        if (route->phase != RoutePhase::Running ||
            phase_ != IoUringTcpHubPhase::Running) {
            return IoUringTcpHubSendResult::Closing;
        }
        if (payload.empty()) return IoUringTcpHubSendResult::EmptyPayload;
        if (route->sendSegments.size() >=
            options_.maxPendingSendSegmentsPerConnection) {
            ++metrics_.connectionSegmentLimitRejections;
            return IoUringTcpHubSendResult::ConnectionSegmentLimit;
        }
        if (payload.size() >
            options_.maxPendingSendBytesPerConnection -
                route->pendingSendBytes) {
            ++metrics_.connectionByteLimitRejections;
            return IoUringTcpHubSendResult::ConnectionByteLimit;
        }
        if (payload.size() >
            options_.maxTotalPendingSendBytes - pendingSendBytes_) {
            ++metrics_.hubByteLimitRejections;
            return IoUringTcpHubSendResult::HubByteLimit;
        }

        // The Pump copies synchronously even if it batches the SQ flush.
        // Keep only the FIFO charge when this entire segment can go now.
        const bool direct = route->sendSegments.empty() &&
            payload.size() <= options_.maxSendBytesPerOperation;
        route->sendSegments.emplace_back(payload, direct);
        // During a short Send's progress callback only the outer consumer
        // has the notice with the suffix. A reentrant append must wait.
        if (!route->sendIdentity.valid() &&
            (direct || !route->sendSegments.front().direct())) {
            IoUringSubmissionResult result;
            try {
                result = submitFrontSend(*route, payload);
            } catch (...) {
                // An allocation failure must not leave a placeholder without
                // a matching Engine operation to retire it.
                route->sendSegments.pop_back();
                throw;
            }
            if (result != IoUringSubmissionResult::Accepted) {
                route->sendSegments.pop_back();
                ++metrics_.engineRejections;
                if (result == IoUringSubmissionResult::RejectedQuiescing ||
                    result == IoUringSubmissionResult::RejectedShutdown) {
                    (void)beginHubStop(
                        IoUringTcpHubCloseReason::EventLoopQuiescing);
                } else {
                    (void)beginRouteClose(
                        *route,
                        IoUringTcpHubCloseReason::EngineRejected,
                        true);
                }
                return IoUringTcpHubSendResult::EngineRejected;
            }
        }
        reservePendingBytes(*route, payload.size());
        ++route->metrics.sendAdmissions;
        ++metrics_.sendAdmissions;
        updateRouteQueueMetrics(*route);
        return IoUringTcpHubSendResult::Accepted;
    }

    IoUringTcpHubReadControlResult pauseRead(Identity identity) {
        assertOwner();
        auto* route = findRoute(identity, true);
        if (route == nullptr) {
            return IoUringTcpHubReadControlResult::StaleConnection;
        }
        if (route->phase == RoutePhase::Closing ||
            phase_ != IoUringTcpHubPhase::Running) {
            return IoUringTcpHubReadControlResult::Closing;
        }
        if (!route->readDesired) {
            return IoUringTcpHubReadControlResult::Unchanged;
        }
        route->readDesired = false;
        if (route->receiveIdentity.valid() &&
            !requestCancellation(
                *route,
                route->receiveIdentity,
                route->retryReceiveCancel,
                true)) {
            (void)beginRouteClose(
                *route,
                IoUringTcpHubCloseReason::EngineRejected,
                true);
            return IoUringTcpHubReadControlResult::EngineRejected;
        }
        return IoUringTcpHubReadControlResult::Applied;
    }

    IoUringTcpHubReadControlResult resumeRead(Identity identity) {
        assertOwner();
        auto* route = findRoute(identity, true);
        if (route == nullptr) {
            return IoUringTcpHubReadControlResult::StaleConnection;
        }
        if (route->phase == RoutePhase::Closing ||
            phase_ != IoUringTcpHubPhase::Running) {
            return IoUringTcpHubReadControlResult::Closing;
        }
        if (route->readDesired) {
            return IoUringTcpHubReadControlResult::Unchanged;
        }
        route->readDesired = true;
        if (!route->receiveIdentity.valid() &&
            submitReceive(*route) != IoUringSubmissionResult::Accepted) {
            ++metrics_.engineRejections;
            (void)beginRouteClose(
                *route,
                IoUringTcpHubCloseReason::EngineRejected,
                true);
            return IoUringTcpHubReadControlResult::EngineRejected;
        }
        return IoUringTcpHubReadControlResult::Applied;
    }

    bool closeConnection(Identity identity, IoUringTcpHubCloseReason reason) {
        assertOwner();
        auto* route = findRoute(identity, true);
        if (route == nullptr) return false;
        return beginRouteClose(*route, reason, true);
    }

    bool shutdownConnection(Identity identity) {
        assertOwner();
        auto* route = findRoute(identity, true);
        if (route == nullptr ||
            phase_ != IoUringTcpHubPhase::Running ||
            route->phase == RoutePhase::Closing) {
            return false;
        }
        if (route->phase == RoutePhase::GracefulDraining) return true;
        route->phase = RoutePhase::GracefulDraining;
        route->closeReason = IoUringTcpHubCloseReason::GracefulShutdown;
        ++route->metrics.closeRequests;
        ++route->metrics.gracefulShutdownRequests;
        ++metrics_.gracefulShutdownRequests;
        if (!route->sendIdentity.valid() && route->sendSegments.empty()) {
            halfCloseWrite(*route);
        }
        return true;
    }

    bool stop() {
        assertOwner();
        return beginHubStop(IoUringTcpHubCloseReason::HubStopped);
    }

    IoUringTcpHubPhase phase() const {
        assertOwnerObservation();
        return phase_;
    }

    IoUringTcpConnectionHubMetrics metrics() const {
        assertOwnerObservation();
        auto snapshot = metrics_;
        snapshot.activeConnections = metrics_.activeConnections;
        snapshot.activeOperationRoutes = activeOperationRoutes_;
        snapshot.pendingSendBytes = pendingSendBytes_;
        snapshot.foreignMutationRejections =
            foreignMutationRejections_.load(std::memory_order_relaxed);
        return snapshot;
    }

    std::shared_future<IoUringTcpConnectionHubStopSummary> stopFuture() const {
        return stopFuture_;
    }

private:
    enum class RoutePhase : std::uint8_t {
        Running,
        GracefulDraining,
        Closing,
    };

    struct SendSegment {
        SendSegment(std::string_view payload, bool direct)
            : storage(direct ? std::string_view{} : payload),
              remaining(payload.size()) {}

        // Empty only for a nonempty segment owned by the Engine or notice.
        std::string storage;
        std::size_t remaining;

        bool direct() const noexcept { return storage.empty(); }

        std::string_view storedPrefix(std::size_t limit) const noexcept {
            if (direct()) return {};
            return std::string_view(storage).substr(storage.size() - remaining, limit);
        }
    };

    struct Route {
        Route(
            Identity value,
            gamenet::net::SocketFd socketFd,
            IoUringTcpConnectionHub::MessageConsumer message,
            IoUringTcpConnectionHub::CloseConsumer close,
            IoUringTcpConnectionHub::OutputProgressConsumer outputProgress)
            : identity(value),
              socket(socketFd),
              messageConsumer(std::move(message)),
              closeConsumer(std::move(close)),
              outputProgressConsumer(std::move(outputProgress)),
              stopFuture(stopPromise.get_future().share()) {}

        Identity identity{};
        gamenet::net::Socket socket;
        IoUringTcpConnectionHub::MessageConsumer messageConsumer;
        IoUringTcpConnectionHub::CloseConsumer closeConsumer;
        IoUringTcpConnectionHub::OutputProgressConsumer
            outputProgressConsumer;
        std::promise<IoUringTcpConnectionHubConnectionStopSummary> stopPromise;
        std::shared_future<IoUringTcpConnectionHubConnectionStopSummary>
            stopFuture;
        std::deque<SendSegment> sendSegments;
        IoUringOperationIdentity receiveIdentity{};
        IoUringOperationIdentity sendIdentity{};
        ConnectionMetrics metrics{};
        RoutePhase phase{RoutePhase::Running};
        IoUringTcpHubCloseReason closeReason{
            IoUringTcpHubCloseReason::Explicit};
        int closeNativeError{};
        std::size_t pendingSendBytes{};
        bool readDesired{true};
        bool writeHalfClosed{false};
        bool retryReceiveCancel{false};
        bool retrySendCancel{false};
    };

    struct Slot {
        std::uint32_t generation{};
        std::unique_ptr<Route> route;
    };

    struct OperationRoute {
        IoUringOperationIdentity operation{};
        Identity connection{};
        IoUringOperationKind kind{IoUringOperationKind::Receive};
        bool active{false};
    };

    void assertOwner() const {
        if (!ownerLoop_->isInLoopThread()) {
            foreignMutationRejections_.fetch_add(1, std::memory_order_relaxed);
            throw std::runtime_error(
                "IoUringTcpConnectionHub used from a different thread");
        }
    }

    void assertOwnerObservation() const {
        if (!ownerLoop_->isInLoopThread()) {
            throw std::runtime_error(
                "IoUringTcpConnectionHub observation used from a different thread");
        }
    }

    Route* findRoute(Identity identity, bool countStale) noexcept {
        if (!identity.valid() || identity.slot >= slots_.size()) {
            if (countStale) ++metrics_.staleConnectionRejections;
            return nullptr;
        }
        auto& slot = slots_[identity.slot];
        if (!slot.route || slot.generation != identity.generation) {
            if (countStale) ++metrics_.staleConnectionRejections;
            return nullptr;
        }
        return slot.route.get();
    }

    bool bindOperation(
        Route& route,
        IoUringOperationIdentity operation,
        IoUringOperationKind kind) noexcept {
        if (!operation.valid() || operation.slot >= operationRoutes_.size() ||
            operationRoutes_[operation.slot].active) {
            ++metrics_.invariantFailures;
            return false;
        }
        operationRoutes_[operation.slot] = {
            .operation = operation,
            .connection = route.identity,
            .kind = kind,
            .active = true,
        };
        ++activeOperationRoutes_;
        metrics_.maxActiveOperationRoutes = (std::max)(
            metrics_.maxActiveOperationRoutes,
            activeOperationRoutes_);
        if (kind == IoUringOperationKind::Receive) {
            ++activeReceives_;
            metrics_.maxActiveReceives = (std::max)(
                metrics_.maxActiveReceives,
                activeReceives_);
        } else if (kind == IoUringOperationKind::Send) {
            ++activeSends_;
            metrics_.maxActiveSends = (std::max)(
                metrics_.maxActiveSends,
                activeSends_);
        }
        return true;
    }

    static IoUringTcpHubListenerMetrics listenerMetricsSnapshot(
        const Listener& listener) noexcept {
        auto snapshot = listener.metrics;
        snapshot.activeAccepts = listener.acceptIdentities.size();
        return snapshot;
    }

    void updateListenerAcceptMetrics(Listener& listener) noexcept {
        listener.metrics.activeAccepts = listener.acceptIdentities.size();
        listener.metrics.maxActiveAccepts = (std::max)(
            listener.metrics.maxActiveAccepts,
            listener.acceptIdentities.size());
    }

    bool bindAcceptOperation(IoUringOperationIdentity operation) noexcept {
        if (!operation.valid() || operation.slot >= operationRoutes_.size() ||
            operationRoutes_[operation.slot].active) {
            ++metrics_.invariantFailures;
            return false;
        }
        operationRoutes_[operation.slot] = {
            .operation = operation,
            .connection = {},
            .kind = IoUringOperationKind::Accept,
            .active = true,
        };
        ++activeOperationRoutes_;
        metrics_.maxActiveOperationRoutes = (std::max)(
            metrics_.maxActiveOperationRoutes,
            activeOperationRoutes_);
        return true;
    }

    bool bindConnectOperation(IoUringOperationIdentity operation) noexcept {
        if (!operation.valid() || operation.slot >= operationRoutes_.size() ||
            operationRoutes_[operation.slot].active) {
            ++metrics_.invariantFailures;
            return false;
        }
        operationRoutes_[operation.slot] = {
            .operation = operation,
            .connection = {},
            .kind = IoUringOperationKind::Connect,
            .active = true,
        };
        ++activeOperationRoutes_;
        metrics_.maxActiveOperationRoutes = (std::max)(
            metrics_.maxActiveOperationRoutes,
            activeOperationRoutes_);
        return true;
    }

    bool requestConnectCancellation() noexcept {
        if (!connector_ || !connector_->operation.valid()) return true;
        auto& attempt = *connector_;
        try {
            const auto result = pump_->cancel(attempt.operation);
            switch (result) {
            case IoUringCancelResult::Accepted:
                ++attempt.metrics.cancellationRequests;
                attempt.retryCancellation = false;
                return true;
            case IoUringCancelResult::AlreadyRequested:
            case IoUringCancelResult::RejectedInvalid:
            case IoUringCancelResult::RejectedShutdown:
                attempt.retryCancellation = false;
                return true;
            case IoUringCancelResult::SubmissionQueueFull:
            case IoUringCancelResult::RejectedNotSubmitted:
                attempt.retryCancellation = true;
                signalMaintenance();
                return false;
            }
        } catch (...) {
            ++attempt.metrics.callbackFailures;
            attempt.retryCancellation = true;
            signalMaintenance();
        }
        return false;
    }

    bool beginConnectStop(
        IoUringTcpHubConnectCloseReason reason,
        int nativeError,
        bool requestCancellation) noexcept {
        if (!connector_ || connector_->phase != ConnectPhase::Running) {
            return false;
        }
        auto& attempt = *connector_;
        attempt.phase = ConnectPhase::Closing;
        attempt.closeReason = reason;
        attempt.closeNativeError = nativeError;
        if (requestCancellation && attempt.operation.valid()) {
            (void)requestConnectCancellation();
        }
        tryPublishConnectStopped();
        return true;
    }

    void tryPublishConnectStopped() noexcept {
        if (!connector_ || connector_->phase != ConnectPhase::Closing ||
            connector_->operation.valid() || connector_->stopPublished) {
            return;
        }
        auto attempt = std::move(connector_);
        attempt->phase = ConnectPhase::Closed;
        attempt->stopPublished = true;
        attempt->retryCancellation = false;
        attempt->factory = {};
        attempt->lease.reset();
        attempt->metrics.activeAttempts = 0;
        if (gamenet::net::sockets::isValid(attempt->socket.fd())) {
            attempt->socket.close();
            ++attempt->metrics.socketCloseCount;
        }
        const auto summary = IoUringTcpHubConnectStopSummary{
            .reason = attempt->closeReason,
            .nativeError = attempt->closeNativeError,
            .operation = lastConnectOperation_,
            .connect = attempt->metrics,
            .connectionResult = attempt->connectionResult,
            .connectionIdentity = attempt->connectionIdentity,
            .operationRetired = true,
            .socketClosed =
                !gamenet::net::sockets::isValid(attempt->socket.fd()) &&
                !attempt->socketTransferred,
            .socketTransferredToConnection = attempt->socketTransferred,
        };
        lastConnectSummary_ = summary;
        try {
            attempt->stopPromise.set_value(summary);
        } catch (...) {
            ++metrics_.invariantFailures;
        }
        if (attempt->stoppedConsumer) {
            try {
                attempt->stoppedConsumer(summary);
            } catch (...) {
                ++metrics_.callbackFailures;
            }
        }
    }

    IoUringSubmissionResult armAcceptWindow() {
        if (!listener_ || listener_->phase != ListenerPhase::Running ||
            phase_ != IoUringTcpHubPhase::Running) {
            return IoUringSubmissionResult::RejectedQuiescing;
        }
        auto& listener = *listener_;
        listener.retryAcceptSubmission = false;
        while (listener.acceptIdentities.size() <
               options_.maxPendingAccepts) {
            const auto outcome = pump_->enqueueAccept(listener.socket.fd());
            if (outcome.result != IoUringSubmissionResult::Accepted) {
                ++listener.metrics.engineRejections;
                return outcome.result;
            }
            if (!bindAcceptOperation(outcome.identity)) {
                ++listener.metrics.engineRejections;
                (void)pump_->cancel(outcome.identity);
                (void)beginHubStop(IoUringTcpHubCloseReason::EngineRejected);
                return IoUringSubmissionResult::RejectedInvalid;
            }
            listener.acceptIdentities.push_back(outcome.identity);
            ++listener.metrics.acceptSubmissions;
            updateListenerAcceptMetrics(listener);
        }
        return IoUringSubmissionResult::Accepted;
    }

    bool requestListenerCancellations() noexcept {
        if (!listener_ || listener_->acceptIdentities.empty()) return true;
        auto& listener = *listener_;
        bool retry = false;
        for (const auto identity : listener.acceptIdentities) {
            try {
                const auto result = pump_->cancel(identity);
                switch (result) {
                case IoUringCancelResult::Accepted:
                    ++listener.metrics.acceptCancellationRequests;
                    break;
                case IoUringCancelResult::AlreadyRequested:
                case IoUringCancelResult::RejectedInvalid:
                case IoUringCancelResult::RejectedShutdown:
                    break;
                case IoUringCancelResult::SubmissionQueueFull:
                case IoUringCancelResult::RejectedNotSubmitted:
                    retry = true;
                    break;
                }
            } catch (...) {
                retry = true;
                ++listener.metrics.engineRejections;
            }
        }
        listener.retryAcceptCancellation = retry;
        if (retry) signalMaintenance();
        return !retry;
    }

    bool beginListenerStop(
        IoUringTcpHubListenerCloseReason reason,
        int nativeError,
        bool requestCancellation) noexcept {
        if (!listener_ || listener_->phase != ListenerPhase::Running) {
            return false;
        }
        auto& listener = *listener_;
        listener.phase = ListenerPhase::Closing;
        listener.closeReason = reason;
        listener.closeNativeError = nativeError;
        ++listener.metrics.stopRequests;
        listener.retryAcceptSubmission = false;
        if (gamenet::net::sockets::isValid(listener.socket.fd())) {
            listener.socket.close();
            ++listener.metrics.listenerSocketCloseCount;
        }
        if (requestCancellation) {
            (void)requestListenerCancellations();
        }
        tryPublishListenerStopped();
        return true;
    }

    void tryPublishListenerStopped() noexcept {
        if (!listener_ || listener_->phase != ListenerPhase::Closing ||
            !listener_->acceptIdentities.empty() || listener_->stopPublished) {
            return;
        }
        auto& listener = *listener_;
        listener.phase = ListenerPhase::Closed;
        listener.stopPublished = true;
        listener.retryAcceptCancellation = false;
        listener.factory = {};
        listener.socketConsumer = {};
        updateListenerAcceptMetrics(listener);
        const auto summary = IoUringTcpHubListenerStopSummary{
            .reason = listener.closeReason,
            .nativeError = listener.closeNativeError,
            .listener = listenerMetricsSnapshot(listener),
            .socketClosed =
                !gamenet::net::sockets::isValid(listener.socket.fd()),
            .acceptsRetired = listener.acceptIdentities.empty(),
        };
        lastListenerSummary_ = summary;
        try {
            listener.stopPromise.set_value(summary);
        } catch (...) {
            ++metrics_.invariantFailures;
        }
        if (listener.stoppedConsumer) {
            try {
                listener.stoppedConsumer(summary);
            } catch (...) {
                ++metrics_.callbackFailures;
            }
        }
    }

    bool removeAcceptIdentity(IoUringOperationIdentity operation) noexcept {
        if (!listener_) return false;
        auto& identities = listener_->acceptIdentities;
        const auto found = std::find_if(
            identities.begin(),
            identities.end(),
            [operation](IoUringOperationIdentity current) {
                return sameOperation(current, operation);
            });
        if (found == identities.end()) return false;
        identities.erase(found);
        updateListenerAcceptMetrics(*listener_);
        return true;
    }

    void maintainAcceptWindow() noexcept {
        if (!listener_ || listener_->phase != ListenerPhase::Running ||
            phase_ != IoUringTcpHubPhase::Running) {
            tryPublishListenerStopped();
            return;
        }
        try {
            const auto result = armAcceptWindow();
            if (result == IoUringSubmissionResult::Accepted) return;
            if (!listener_->acceptIdentities.empty()) {
                listener_->retryAcceptSubmission = true;
                return;
            }
            (void)beginListenerStop(
                result == IoUringSubmissionResult::RejectedQuiescing ||
                        result == IoUringSubmissionResult::RejectedShutdown
                    ? IoUringTcpHubListenerCloseReason::EventLoopQuiescing
                    : IoUringTcpHubListenerCloseReason::EngineRejected,
                0,
                false);
        } catch (...) {
            ++listener_->metrics.engineRejections;
            (void)beginListenerStop(
                IoUringTcpHubListenerCloseReason::EngineRejected,
                0,
                true);
        }
    }

    IoUringSubmissionResult submitReceive(Route& route) {
        if (phase_ != IoUringTcpHubPhase::Running ||
            route.phase == RoutePhase::Closing || !route.readDesired ||
            route.receiveIdentity.valid()) {
            return IoUringSubmissionResult::Accepted;
        }
        const auto outcome = pump_->enqueueRecv(
            route.socket.fd(),
            options_.maxReceiveBytes);
        if (outcome.result != IoUringSubmissionResult::Accepted) {
            return outcome.result;
        }
        route.receiveIdentity = outcome.identity;
        if (!bindOperation(
                route,
                outcome.identity,
                IoUringOperationKind::Receive)) {
            (void)pump_->cancel(outcome.identity);
            return IoUringSubmissionResult::RejectedInvalid;
        }
        ++route.metrics.receiveSubmissions;
        route.metrics.maxActiveReceives = 1;
        return IoUringSubmissionResult::Accepted;
    }

    IoUringSubmissionResult submitFrontSend(
        Route& route, std::string_view directPayload) {
        if (route.sendSegments.empty() || route.sendIdentity.valid()) {
            return IoUringSubmissionResult::Accepted;
        }
        const auto& front = route.sendSegments.front();
        const auto payload = front.direct()
            ? directPayload
            : front.storedPrefix(options_.maxSendBytesPerOperation);
        const auto outcome = pump_->enqueueSend(route.socket.fd(), payload);
        if (outcome.result != IoUringSubmissionResult::Accepted) {
            return outcome.result;
        }
        route.sendIdentity = outcome.identity;
        if (!bindOperation(route, outcome.identity, IoUringOperationKind::Send)) {
            (void)pump_->cancel(outcome.identity);
            return IoUringSubmissionResult::RejectedInvalid;
        }
        ++route.metrics.sendSubmissions;
        route.metrics.maxActiveSends = 1;
        return IoUringSubmissionResult::Accepted;
    }

    bool requestCancellation(
        Route& route,
        IoUringOperationIdentity identity,
        bool& retry,
        bool receive) {
        if (!identity.valid()) {
            retry = false;
            return true;
        }
        const auto result = pump_->cancel(identity);
        switch (result) {
        case IoUringCancelResult::Accepted:
        case IoUringCancelResult::AlreadyRequested:
            retry = false;
            if (receive) ++route.metrics.receiveCancelRequests;
            return true;
        case IoUringCancelResult::SubmissionQueueFull:
            retry = true;
            signalMaintenance();
            return true;
        case IoUringCancelResult::RejectedInvalid:
            // Engine releases the active operation before its terminal notice
            // is dispatched. The still-active Hub route entry proves that
            // this exact generation is already terminal and needs no cancel.
            retry = false;
            return true;
        case IoUringCancelResult::RejectedNotSubmitted:
            retry = true;
            signalMaintenance();
            return true;
        case IoUringCancelResult::RejectedShutdown:
            retry = false;
            ++metrics_.engineRejections;
            return phase_ != IoUringTcpHubPhase::Running;
        }
        return false;
    }

    bool beginRouteClose(
        Route& route,
        IoUringTcpHubCloseReason reason,
        bool requestLocalCancellations,
        int nativeError = 0) {
        if (route.phase == RoutePhase::Closing) {
            if (route.closeNativeError == 0 && nativeError != 0) {
                route.closeNativeError = nativeError;
            }
            return false;
        }
        const bool preservingGracefulReason =
            route.phase == RoutePhase::GracefulDraining;
        route.phase = RoutePhase::Closing;
        ++closingRoutes_;
        if (!preservingGracefulReason) route.closeReason = reason;
        route.closeNativeError = nativeError;
        route.readDesired = false;
        ++route.metrics.closeRequests;
        discardQueuedSendSegmentsAfterActive(route);
        if (requestLocalCancellations &&
            phase_ == IoUringTcpHubPhase::Running) {
            (void)requestCancellation(
                route,
                route.receiveIdentity,
                route.retryReceiveCancel,
                true);
            (void)requestCancellation(
                route,
                route.sendIdentity,
                route.retrySendCancel,
                false);
        }
        if (!route.receiveIdentity.valid() &&
            !route.sendIdentity.valid()) {
            finalizeReadyRoutes();
        }
        return true;
    }

    static IoUringTcpHubListenerCloseReason mapListenerCloseReason(
        IoUringTcpHubCloseReason reason) noexcept {
        switch (reason) {
        case IoUringTcpHubCloseReason::EventLoopQuiescing:
            return IoUringTcpHubListenerCloseReason::EventLoopQuiescing;
        case IoUringTcpHubCloseReason::Destroyed:
            return IoUringTcpHubListenerCloseReason::Destroyed;
        case IoUringTcpHubCloseReason::EngineRejected:
            return IoUringTcpHubListenerCloseReason::EngineRejected;
        case IoUringTcpHubCloseReason::HubStopped:
            return IoUringTcpHubListenerCloseReason::HubStopped;
        case IoUringTcpHubCloseReason::CallbackFailed:
            return IoUringTcpHubListenerCloseReason::CallbackFailed;
        case IoUringTcpHubCloseReason::Explicit:
        case IoUringTcpHubCloseReason::GracefulShutdown:
        case IoUringTcpHubCloseReason::PeerClosed:
        case IoUringTcpHubCloseReason::ReceiveFailed:
        case IoUringTcpHubCloseReason::SendFailed:
            return IoUringTcpHubListenerCloseReason::HubStopped;
        }
        return IoUringTcpHubListenerCloseReason::HubStopped;
    }

    bool beginHubStop(IoUringTcpHubCloseReason reason) {
        if (phase_ != IoUringTcpHubPhase::Running) return false;
        (void)beginListenerStop(mapListenerCloseReason(reason), 0, true);
        (void)beginConnectStop(
            reason == IoUringTcpHubCloseReason::EventLoopQuiescing
                ? IoUringTcpHubConnectCloseReason::EventLoopQuiescing
                : IoUringTcpHubConnectCloseReason::HubStopped,
            0,
            true);
        phase_ = IoUringTcpHubPhase::Quiescing;
        hubCloseReason_ = reason;
        for (auto& slot : slots_) {
            if (slot.route) {
                (void)beginRouteClose(*slot.route, reason, false);
            }
        }
        pump_->beginQuiesce();
        return true;
    }

    void handleNotice(IoUringCompletionNotice& notice) noexcept {
        ++consumerDepth_;
        metrics_.maxConsumerDepth =
            (std::max)(metrics_.maxConsumerDepth, consumerDepth_);
        if (ownerLoop_->phase() != gamenet::net::EventLoopPhase::Running &&
            phase_ == IoUringTcpHubPhase::Running) {
            (void)beginHubStop(
                IoUringTcpHubCloseReason::EventLoopQuiescing);
        }
        try {
            dispatchNotice(notice);
        } catch (...) {
            ++metrics_.callbackFailures;
            (void)beginHubStop(IoUringTcpHubCloseReason::EngineRejected);
        }
        --consumerDepth_;
        if (consumerDepth_ == 0) finalizeReadyRoutes();
    }

    void dispatchNotice(IoUringCompletionNotice& notice) {
        const auto operation = notice.identity();
        if (!operation.valid() || operation.slot >= operationRoutes_.size()) {
            recordRoutingFailure();
            return;
        }
        auto& entry = operationRoutes_[operation.slot];
        if (!entry.active || !sameOperation(entry.operation, operation) ||
            entry.kind != notice.kind()) {
            recordRoutingFailure();
            return;
        }
        const auto connection = entry.connection;
        const auto kind = entry.kind;
        entry = {};
        --activeOperationRoutes_;
        if (kind == IoUringOperationKind::Receive) {
            if (activeReceives_ == 0) {
                recordRoutingFailure();
                return;
            }
            --activeReceives_;
        } else if (kind == IoUringOperationKind::Send) {
            if (activeSends_ == 0) {
                recordRoutingFailure();
                return;
            }
            --activeSends_;
        }
        if (kind == IoUringOperationKind::Accept) {
            if (!removeAcceptIdentity(operation)) {
                recordRoutingFailure();
                return;
            }
            handleAcceptNotice(notice);
            tryPublishListenerStopped();
            return;
        }
        if (kind == IoUringOperationKind::Connect) {
            if (!connector_ ||
                !sameOperation(connector_->operation, operation)) {
                recordRoutingFailure();
                return;
            }
            connector_->operation = {};
            connector_->retryCancellation = false;
            connector_->metrics.activeAttempts = 0;
            handleConnectNotice(notice);
            tryPublishConnectStopped();
            return;
        }
        auto* route = findRoute(connection, false);
        if (route == nullptr) {
            recordRoutingFailure();
            return;
        }

        if (notice.kind() == IoUringOperationKind::Receive) {
            if (!sameOperation(route->receiveIdentity, operation)) {
                recordRoutingFailure();
                return;
            }
            route->receiveIdentity = {};
            route->retryReceiveCancel = false;
            handleReceiveNotice(*route, notice);
            return;
        }
        if (notice.kind() == IoUringOperationKind::Send) {
            if (!sameOperation(route->sendIdentity, operation)) {
                recordRoutingFailure();
                return;
            }
            route->sendIdentity = {};
            route->retrySendCancel = false;
            handleSendNotice(*route, notice);
            return;
        }
        recordRoutingFailure();
    }

    void handleConnectNotice(IoUringCompletionNotice& notice) {
        if (!connector_) {
            recordRoutingFailure();
            return;
        }
        auto& attempt = *connector_;
        ++attempt.metrics.terminals;
        if (notice.status() == IoUringCompletionStatus::Cancelled) {
            ++attempt.metrics.cancellations;
        }

        if (attempt.phase == ConnectPhase::Closing ||
            phase_ != IoUringTcpHubPhase::Running) {
            if (attempt.phase == ConnectPhase::Running) {
                attempt.phase = ConnectPhase::Closing;
                attempt.closeReason =
                    IoUringTcpHubConnectCloseReason::EventLoopQuiescing;
            }
            return;
        }

        if (notice.status() != IoUringCompletionStatus::Succeeded) {
            ++attempt.metrics.failures;
            attempt.phase = ConnectPhase::Closing;
            attempt.closeReason =
                notice.status() == IoUringCompletionStatus::Cancelled
                ? IoUringTcpHubConnectCloseReason::Explicit
                : IoUringTcpHubConnectCloseReason::ConnectFailed;
            attempt.closeNativeError = notice.nativeError();
            return;
        }

        IoUringTcpHubAcceptedConnectionCallbacks callbacks;
        try {
            callbacks = attempt.factory();
        } catch (...) {
            ++attempt.metrics.callbackFailures;
            attempt.phase = ConnectPhase::Closing;
            attempt.closeReason =
                IoUringTcpHubConnectCloseReason::CallbackFailed;
            return;
        }

        auto added = addConnection(
            attempt.socket.releaseFd(),
            std::move(callbacks.messageConsumer),
            std::move(callbacks.closeConsumer),
            std::move(callbacks.outputProgressConsumer));
        attempt.connectionResult = added.result;
        attempt.connectionIdentity = added.identity;
        if (added.result == IoUringTcpHubAddResult::Accepted) {
            attempt.socketTransferred = true;
            ++attempt.metrics.socketTransferCount;
        } else {
            ++attempt.metrics.socketCloseCount;
        }

        bool settlementSucceeded = true;
        if (callbacks.settlementConsumer) {
            try {
                callbacks.settlementConsumer(added);
            } catch (...) {
                settlementSucceeded = false;
                ++attempt.metrics.callbackFailures;
            }
        }
        if (!settlementSucceeded) {
            if (added.result == IoUringTcpHubAddResult::Accepted) {
                (void)closeConnection(
                    added.identity,
                    IoUringTcpHubCloseReason::CallbackFailed);
            }
            attempt.phase = ConnectPhase::Closing;
            attempt.closeReason =
                IoUringTcpHubConnectCloseReason::CallbackFailed;
            return;
        }

        attempt.phase = ConnectPhase::Closing;
        if (added.result == IoUringTcpHubAddResult::Accepted) {
            ++attempt.metrics.successes;
            attempt.closeReason = IoUringTcpHubConnectCloseReason::Connected;
        } else {
            ++attempt.metrics.failures;
            attempt.closeReason =
                added.result == IoUringTcpHubAddResult::RejectedQuiescing ||
                        added.result == IoUringTcpHubAddResult::RejectedShutdown
                    ? IoUringTcpHubConnectCloseReason::EventLoopQuiescing
                    : IoUringTcpHubConnectCloseReason::EngineRejected;
        }
    }

    void recordRoutingFailure() noexcept {
        ++metrics_.invariantFailures;
        (void)beginHubStop(IoUringTcpHubCloseReason::EngineRejected);
    }

    void handleAcceptNotice(IoUringCompletionNotice& notice) {
        if (!listener_) {
            recordRoutingFailure();
            return;
        }
        auto& listener = *listener_;
        ++listener.metrics.acceptTerminals;

        if (notice.status() == IoUringCompletionStatus::Cancelled) {
            ++listener.metrics.acceptCancellations;
            if (listener.phase == ListenerPhase::Running) {
                ++listener.metrics.engineRejections;
                (void)beginListenerStop(
                    IoUringTcpHubListenerCloseReason::EngineRejected,
                    notice.nativeError(),
                    true);
            }
            return;
        }
        if (notice.status() != IoUringCompletionStatus::Succeeded) {
            if (listener.phase == ListenerPhase::Running &&
                isTransientAcceptError(notice.nativeError())) {
                ++listener.metrics.transientAcceptFailures;
                maintainAcceptWindow();
                return;
            }
            if (listener.phase == ListenerPhase::Running) {
                (void)beginListenerStop(
                    IoUringTcpHubListenerCloseReason::AcceptFailed,
                    notice.nativeError(),
                    true);
            }
            return;
        }

        gamenet::net::Socket accepted(notice.releaseAcceptedSocket());
        ++listener.metrics.acceptedSockets;
        if (!gamenet::net::sockets::isValid(accepted.fd())) {
            ++listener.metrics.engineRejections;
            (void)beginListenerStop(
                IoUringTcpHubListenerCloseReason::EngineRejected,
                0,
                true);
            return;
        }
        if (listener.phase != ListenerPhase::Running ||
            phase_ != IoUringTcpHubPhase::Running) {
            ++listener.metrics.acceptedSocketRejections;
            return;
        }

        if (listener.socketConsumer) {
            sockaddr_storage peerStorage{};
            if (!gamenet::net::sockets::tryGetPeerAddr(
                    accepted.fd(), &peerStorage)) {
                ++listener.metrics.engineRejections;
                ++listener.metrics.acceptedSocketRejections;
                (void)beginListenerStop(
                    IoUringTcpHubListenerCloseReason::EngineRejected,
                    gamenet::net::sockets::lastError(),
                    true);
                return;
            }
            IoUringTcpHubAcceptedSocketResult result{
                IoUringTcpHubAcceptedSocketResult::RejectedInvalid};
            try {
                result = listener.socketConsumer(
                    std::make_unique<gamenet::net::Socket>(
                        accepted.releaseFd()),
                    gamenet::net::InetAddress(peerStorage));
            } catch (...) {
                ++listener.metrics.callbackFailures;
                ++listener.metrics.acceptedSocketRejections;
                (void)beginListenerStop(
                    IoUringTcpHubListenerCloseReason::CallbackFailed,
                    0,
                    true);
                return;
            }
            if (result == IoUringTcpHubAcceptedSocketResult::Accepted) {
                ++listener.metrics.acceptedSocketHandoffs;
            } else {
                ++listener.metrics.acceptedSocketRejections;
                if (result == IoUringTcpHubAcceptedSocketResult::QueueFull) {
                    ++listener.metrics.handoffQueueFullRejections;
                } else if (
                    result ==
                    IoUringTcpHubAcceptedSocketResult::WorkerShutdown) {
                    ++listener.metrics.handoffShutdownRejections;
                }
            }
            maintainAcceptWindow();
            return;
        }

        IoUringTcpHubAcceptedConnectionCallbacks callbacks;
        try {
            callbacks = listener.factory();
        } catch (...) {
            ++listener.metrics.callbackFailures;
            ++listener.metrics.acceptedSocketRejections;
            (void)beginListenerStop(
                IoUringTcpHubListenerCloseReason::CallbackFailed,
                0,
                true);
            return;
        }
        if (listener.phase != ListenerPhase::Running ||
            phase_ != IoUringTcpHubPhase::Running) {
            ++listener.metrics.acceptedSocketRejections;
            settleAcceptedCallbacks(
                callbacks,
                {.result = IoUringTcpHubAddResult::RejectedQuiescing});
            return;
        }
        if (!callbacks.messageConsumer) {
            ++listener.metrics.callbackFailures;
            ++listener.metrics.acceptedSocketRejections;
            settleAcceptedCallbacks(
                callbacks,
                {.result = IoUringTcpHubAddResult::RejectedInvalid});
            (void)beginListenerStop(
                IoUringTcpHubListenerCloseReason::CallbackFailed,
                0,
                true);
            return;
        }

        IoUringTcpConnectionHubAddOutcome added;
        try {
            added = addConnection(
                accepted.releaseFd(),
                std::move(callbacks.messageConsumer),
                std::move(callbacks.closeConsumer),
                std::move(callbacks.outputProgressConsumer));
        } catch (...) {
            ++listener.metrics.engineRejections;
            ++listener.metrics.acceptedSocketRejections;
            (void)beginListenerStop(
                IoUringTcpHubListenerCloseReason::EngineRejected,
                0,
                true);
            return;
        }
        bool stopForAdmissionFailure = false;
        if (added.result == IoUringTcpHubAddResult::Accepted) {
            ++listener.metrics.connectionsAdmitted;
        } else {
            ++listener.metrics.acceptedSocketRejections;
            if (added.result == IoUringTcpHubAddResult::ConnectionLimit) {
                ++listener.metrics.connectionLimitRejections;
            } else if (listener.phase == ListenerPhase::Running &&
                       phase_ == IoUringTcpHubPhase::Running) {
                stopForAdmissionFailure = true;
            }
        }
        if (!settleAcceptedCallbacks(callbacks, added)) {
            if (added.result == IoUringTcpHubAddResult::Accepted) {
                (void)closeConnection(
                    added.identity,
                    IoUringTcpHubCloseReason::CallbackFailed);
            }
            (void)beginListenerStop(
                IoUringTcpHubListenerCloseReason::CallbackFailed,
                0,
                true);
            return;
        }
        if (stopForAdmissionFailure) {
            (void)beginListenerStop(
                IoUringTcpHubListenerCloseReason::EngineRejected,
                0,
                true);
            return;
        }
        maintainAcceptWindow();
    }

    bool settleAcceptedCallbacks(
        IoUringTcpHubAcceptedConnectionCallbacks& callbacks,
        const IoUringTcpConnectionHubAddOutcome& outcome) noexcept {
        if (!callbacks.settlementConsumer) return true;
        try {
            callbacks.settlementConsumer(outcome);
            return true;
        } catch (...) {
            if (listener_) ++listener_->metrics.callbackFailures;
            return false;
        }
    }

    void handleReceiveNotice(
        Route& route,
        IoUringCompletionNotice& notice) {
        ++route.metrics.receiveTerminals;
        if (notice.status() == IoUringCompletionStatus::Cancelled) {
            ++route.metrics.receiveCancellations;
            if (route.phase != RoutePhase::Closing && route.readDesired &&
                submitReceive(route) != IoUringSubmissionResult::Accepted) {
                ++metrics_.engineRejections;
                (void)beginRouteClose(
                    route,
                    IoUringTcpHubCloseReason::EngineRejected,
                    true);
            }
            return;
        }
        if (route.phase == RoutePhase::Closing) return;
        if (notice.status() != IoUringCompletionStatus::Succeeded) {
            (void)beginRouteClose(
                route,
                IoUringTcpHubCloseReason::ReceiveFailed,
                true,
                notice.nativeError());
            return;
        }
        if (notice.bytesTransferred() == 0) {
            (void)beginRouteClose(
                route,
                IoUringTcpHubCloseReason::PeerClosed,
                true);
            return;
        }
        if (notice.bytesTransferred() != notice.payload().size()) {
            ++metrics_.invariantFailures;
            (void)beginRouteClose(
                route,
                IoUringTcpHubCloseReason::EngineRejected,
                true);
            return;
        }

        ++route.metrics.messagesDelivered;
        route.metrics.bytesReceived += notice.bytesTransferred();
        ++metrics_.messagesDelivered;
        metrics_.bytesReceived += notice.bytesTransferred();
        try {
            route.messageConsumer(route.identity, notice.payload());
        } catch (...) {
            ++route.metrics.callbackFailures;
            ++metrics_.callbackFailures;
            (void)beginRouteClose(
                route,
                IoUringTcpHubCloseReason::CallbackFailed,
                true);
            return;
        }
        if (phase_ == IoUringTcpHubPhase::Running &&
            route.phase != RoutePhase::Closing && route.readDesired &&
            !route.receiveIdentity.valid() &&
            submitReceive(route) != IoUringSubmissionResult::Accepted) {
            ++metrics_.engineRejections;
            (void)beginRouteClose(
                route,
                IoUringTcpHubCloseReason::EngineRejected,
                true);
        }
    }

    void handleSendNotice(Route& route, IoUringCompletionNotice& notice) {
        ++route.metrics.sendTerminals;
        if (route.sendSegments.empty()) {
            recordRoutingFailure();
            return;
        }
        auto& front = route.sendSegments.front();
        const auto submittedBytes =
            (std::min)(front.remaining, options_.maxSendBytesPerOperation);
        const bool direct = front.direct();
        const bool validSuccess =
            notice.status() == IoUringCompletionStatus::Succeeded &&
            notice.bytesTransferred() != 0 &&
            notice.bytesTransferred() <= submittedBytes &&
            notice.payload().size() == submittedBytes &&
            (direct || notice.payload() == front.storedPrefix(submittedBytes));
        if (!validSuccess) {
            discardFrontSendSegment(route);
            if (route.phase != RoutePhase::Closing) {
                (void)beginRouteClose(
                    route,
                    IoUringTcpHubCloseReason::SendFailed,
                    true,
                    notice.nativeError());
            }
            return;
        }

        const auto transferred = notice.bytesTransferred();
        route.metrics.bytesSent += transferred;
        metrics_.bytesSent += transferred;
        releasePendingBytes(route, transferred, false);
        front.remaining -= transferred;
        // Send notices own the entire submission through consumer return.
        // Never store this view in the route or defer the copy to flush.
        const auto retry = direct
            ? notice.payload().substr(transferred)
            : std::string_view{};
        if (front.remaining == 0) route.sendSegments.pop_front();
        updateRouteQueueMetrics(route);

        if (route.outputProgressConsumer) {
            try {
                route.outputProgressConsumer(
                    route.identity,
                    route.pendingSendBytes);
            } catch (...) {
                ++route.metrics.callbackFailures;
                ++metrics_.callbackFailures;
                (void)beginRouteClose(
                    route,
                    IoUringTcpHubCloseReason::CallbackFailed,
                    true);
            }
        }

        if (route.phase == RoutePhase::Closing) {
            // Progress may have submitted a new Send and then closed. Its
            // charge remains live until that operation's own terminal.
            discardQueuedSendSegmentsAfterActive(route);
            return;
        }
        if (!route.sendSegments.empty() &&
            submitFrontSend(route, retry) != IoUringSubmissionResult::Accepted) {
            ++metrics_.engineRejections;
            (void)beginRouteClose(
                route,
                IoUringTcpHubCloseReason::EngineRejected,
                true);
            return;
        }
        if (route.phase == RoutePhase::GracefulDraining &&
            route.sendSegments.empty() && !route.sendIdentity.valid()) {
            halfCloseWrite(route);
        }
    }

    void halfCloseWrite(Route& route) noexcept {
        if (route.writeHalfClosed || route.phase == RoutePhase::Closing) return;
        route.socket.shutdownWrite();
        route.writeHalfClosed = true;
        ++route.metrics.writeHalfCloses;
        ++metrics_.writeHalfCloses;
    }

    void reservePendingBytes(Route& route, std::size_t bytes) noexcept {
        route.pendingSendBytes += bytes;
        pendingSendBytes_ += bytes;
        metrics_.pendingSendBytes = pendingSendBytes_;
        metrics_.maxPendingSendBytes =
            (std::max)(metrics_.maxPendingSendBytes, pendingSendBytes_);
    }

    void releasePendingBytes(
        Route& route,
        std::size_t bytes,
        bool discarded) noexcept {
        if (bytes > route.pendingSendBytes || bytes > pendingSendBytes_) {
            ++metrics_.invariantFailures;
            bytes = (std::min)(bytes, route.pendingSendBytes);
            bytes = (std::min)(bytes, pendingSendBytes_);
        }
        route.pendingSendBytes -= bytes;
        pendingSendBytes_ -= bytes;
        if (discarded) {
            route.metrics.bytesDiscarded += bytes;
            metrics_.bytesDiscarded += bytes;
        }
        metrics_.pendingSendBytes = pendingSendBytes_;
    }

    void discardFrontSendSegment(Route& route) noexcept {
        if (route.sendSegments.empty()) return;
        const auto bytes = route.sendSegments.front().remaining;
        releasePendingBytes(route, bytes, true);
        route.sendSegments.pop_front();
        updateRouteQueueMetrics(route);
    }

    void discardQueuedSendSegmentsAfterActive(Route& route) noexcept {
        const std::size_t retained = route.sendIdentity.valid() ? 1U : 0U;
        while (route.sendSegments.size() > retained) {
            const auto bytes = route.sendSegments.back().remaining;
            releasePendingBytes(route, bytes, true);
            route.sendSegments.pop_back();
        }
        updateRouteQueueMetrics(route);
    }

    void discardAllSendSegments(Route& route) noexcept {
        while (!route.sendSegments.empty()) {
            discardFrontSendSegment(route);
        }
    }

    void updateRouteQueueMetrics(Route& route) noexcept {
        route.metrics.pendingSendBytes = route.pendingSendBytes;
        route.metrics.pendingSendSegments = route.sendSegments.size();
        route.metrics.maxPendingSendBytes = (std::max)(
            route.metrics.maxPendingSendBytes,
            route.pendingSendBytes);
        route.metrics.maxPendingSendSegments = (std::max)(
            route.metrics.maxPendingSendSegments,
            route.sendSegments.size());
    }

    void finalizeReadyRoutes() {
        if (consumerDepth_ != 0 || finalizing_ ||
            phase_ != IoUringTcpHubPhase::Running || closingRoutes_ == 0) {
            return;
        }
        finalizing_ = true;
        bool progress = true;
        while (progress && phase_ == IoUringTcpHubPhase::Running &&
               closingRoutes_ != 0) {
            progress = false;
            for (std::size_t index = 0; index < slots_.size(); ++index) {
                auto* route = slots_[index].route.get();
                if (route == nullptr || route->phase != RoutePhase::Closing ||
                    route->receiveIdentity.valid() ||
                    route->sendIdentity.valid()) {
                    continue;
                }
                finalizeRoute(index);
                progress = true;
                // Re-read after callbacks: they may close another route or
                // start aggregate stop while this scan is active.
                if (phase_ != IoUringTcpHubPhase::Running ||
                    closingRoutes_ == 0) {
                    break;
                }
            }
        }
        finalizing_ = false;
    }

    void finalizeRoute(std::size_t index) {
        auto route = std::move(slots_[index].route);
        if (!route) return;
        // Retire before callbacks: they may reuse this slot and close a new
        // generation (or a neighboring route) while finalizing_ is still set.
        --closingRoutes_;
        discardAllSendSegments(*route);
        route->socket.close();
        ++metrics_.socketCloseCount;
        --metrics_.activeConnections;
        ++metrics_.connectionsRetired;
        updateRouteQueueMetrics(*route);
        const auto summary = IoUringTcpConnectionHubConnectionStopSummary{
            .identity = route->identity,
            .reason = route->closeReason,
            .nativeError = route->closeNativeError,
            .connection = route->metrics,
            .socketClosed =
                !gamenet::net::sockets::isValid(route->socket.fd()),
        };
        route->stopPromise.set_value(summary);
        if (route->closeConsumer) {
            try {
                route->closeConsumer(route->identity, route->closeReason);
            } catch (...) {
                ++metrics_.callbackFailures;
            }
        }
    }

    void signalMaintenance() noexcept {
        if (!maintenanceAttached_) return;
        (void)maintenanceSource_.signal();
    }

    void driveMaintenance() {
        assertOwner();
        if (phase_ != IoUringTcpHubPhase::Running) return;
        bool retryRemains = false;
        if (connector_ && connector_->phase == ConnectPhase::Closing &&
            connector_->retryCancellation) {
            (void)requestConnectCancellation();
            retryRemains = connector_->retryCancellation;
        }
        if (listener_ && listener_->phase == ListenerPhase::Closing &&
            listener_->retryAcceptCancellation) {
            (void)requestListenerCancellations();
            retryRemains = listener_->retryAcceptCancellation;
        }
        if (listener_ && listener_->phase == ListenerPhase::Running &&
            listener_->retryAcceptSubmission) {
            const auto result = armAcceptWindow();
            listener_->retryAcceptSubmission =
                result != IoUringSubmissionResult::Accepted;
        }
        for (auto& slot : slots_) {
            auto* route = slot.route.get();
            if (route == nullptr) continue;
            if (route->retryReceiveCancel && route->receiveIdentity.valid()) {
                (void)requestCancellation(
                    *route,
                    route->receiveIdentity,
                    route->retryReceiveCancel,
                    true);
            }
            if (route->retrySendCancel && route->sendIdentity.valid()) {
                (void)requestCancellation(
                    *route,
                    route->sendIdentity,
                    route->retrySendCancel,
                    false);
            }
            retryRemains = retryRemains || route->retryReceiveCancel ||
                route->retrySendCancel;
        }
        if (retryRemains) signalMaintenance();
    }

    void handlePumpStopped(
        const IoUringEventLoopPumpStopSummary& pumpSummary) noexcept {
        if (phase_ == IoUringTcpHubPhase::Running) {
            hubCloseReason_ =
                ownerLoop_->phase() == gamenet::net::EventLoopPhase::Running
                ? IoUringTcpHubCloseReason::EngineRejected
                : IoUringTcpHubCloseReason::EventLoopQuiescing;
            (void)beginListenerStop(
                mapListenerCloseReason(hubCloseReason_),
                0,
                false);
            (void)beginConnectStop(
                ownerLoop_->phase() ==
                        gamenet::net::EventLoopPhase::Running
                    ? IoUringTcpHubConnectCloseReason::EngineRejected
                    : IoUringTcpHubConnectCloseReason::EventLoopQuiescing,
                0,
                false);
            phase_ = IoUringTcpHubPhase::Quiescing;
            for (auto& slot : slots_) {
                if (slot.route) {
                    (void)beginRouteClose(
                        *slot.route,
                        hubCloseReason_,
                        false);
                }
            }
        }

        if (activeOperationRoutes_ != 0) {
            ++metrics_.invariantFailures;
            for (auto& operation : operationRoutes_) operation = {};
            activeOperationRoutes_ = 0;
        }
        if (listener_ && !listener_->acceptIdentities.empty()) {
            ++metrics_.invariantFailures;
            listener_->acceptIdentities.clear();
            updateListenerAcceptMetrics(*listener_);
        }
        if (connector_ && connector_->operation.valid()) {
            ++metrics_.invariantFailures;
            connector_->operation = {};
            connector_->metrics.activeAttempts = 0;
        }
        if (listener_ && listener_->phase == ListenerPhase::Running) {
            (void)beginListenerStop(
                mapListenerCloseReason(hubCloseReason_),
                0,
                false);
        }
        tryPublishListenerStopped();
        if (connector_ && connector_->phase == ConnectPhase::Running) {
            (void)beginConnectStop(
                IoUringTcpHubConnectCloseReason::EngineRejected,
                0,
                false);
        }
        tryPublishConnectStopped();
        for (auto& slot : slots_) {
            if (!slot.route) continue;
            slot.route->receiveIdentity = {};
            slot.route->sendIdentity = {};
            slot.route->retryReceiveCancel = false;
            slot.route->retrySendCancel = false;
        }
        detachMaintenanceNoThrow();
        phase_ = IoUringTcpHubPhase::Stopped;
        for (std::size_t index = 0; index < slots_.size(); ++index) {
            if (slots_[index].route) finalizeRoute(index);
        }

        const auto summary = IoUringTcpConnectionHubStopSummary{
            .hub = metrics(),
            .pump = pumpSummary,
            .listener = lastListenerSummary_,
            .connect = lastConnectSummary_,
            .allConnectionsStopped = metrics_.activeConnections == 0 &&
                activeOperationRoutes_ == 0 && pendingSendBytes_ == 0 &&
                (!listener_ || listener_->phase == ListenerPhase::Closed) &&
                !connector_,
        };
        if (!stopPublished_) {
            stopPublished_ = true;
            stopPromise_.set_value(summary);
        }
        if (stoppedConsumer_) {
            try {
                stoppedConsumer_(summary);
            } catch (...) {
                ++metrics_.callbackFailures;
            }
        }
    }

    void detachMaintenanceNoThrow() noexcept {
        if (!maintenanceAttached_) return;
        try {
            gamenet::net::detail::EventLoopLifecycleRegistry::detach(
                *ownerLoop_,
                maintenanceSource_);
        } catch (...) {
        }
        maintenanceAttached_ = false;
    }

    gamenet::net::EventLoop* ownerLoop_;
    IoUringTcpConnectionHubOptions options_;
    IoUringTcpConnectionHub::StoppedConsumer stoppedConsumer_;
    std::promise<IoUringTcpConnectionHubStopSummary> stopPromise_;
    std::shared_future<IoUringTcpConnectionHubStopSummary> stopFuture_;
    std::vector<Slot> slots_;
    std::vector<OperationRoute> operationRoutes_;
    std::unique_ptr<Listener> listener_;
    std::unique_ptr<ConnectAttempt> connector_;
    std::optional<IoUringTcpHubListenerStopSummary> lastListenerSummary_;
    std::optional<IoUringTcpHubConnectStopSummary> lastConnectSummary_;
    IoUringOperationIdentity lastConnectOperation_{};
    std::unique_ptr<IoUringEventLoopPump> pump_;
    gamenet::net::EventLoopLifecycleSource maintenanceSource_;
    IoUringTcpConnectionHubMetrics metrics_{};
    mutable std::atomic<std::uint64_t> foreignMutationRejections_{0};
    IoUringTcpHubPhase phase_{IoUringTcpHubPhase::Running};
    IoUringTcpHubCloseReason hubCloseReason_{
        IoUringTcpHubCloseReason::HubStopped};
    std::size_t activeOperationRoutes_{};
    std::size_t activeReceives_{};
    std::size_t activeSends_{};
    std::size_t pendingSendBytes_{};
    std::size_t closingRoutes_{};
    std::size_t consumerDepth_{};
    bool maintenanceAttached_{false};
    bool finalizing_{false};
    bool stopPublished_{false};
};

IoUringTcpConnectionHub::IoUringTcpConnectionHub(
    gamenet::net::EventLoop* ownerLoop,
    IoUringTcpConnectionHubOptions options,
    StoppedConsumer stoppedConsumer)
    : impl_(std::make_unique<IoUringTcpConnectionHubImpl>(
          ownerLoop,
          options,
          std::move(stoppedConsumer))) {
    impl_->initialize();
}

IoUringTcpConnectionHub::~IoUringTcpConnectionHub() = default;

IoUringTcpConnectionHubAddOutcome IoUringTcpConnectionHub::addConnection(
    gamenet::net::SocketFd establishedSocket,
    MessageConsumer messageConsumer,
    CloseConsumer closeConsumer,
    OutputProgressConsumer outputProgressConsumer) {
    return impl_->addConnection(
        establishedSocket,
        std::move(messageConsumer),
        std::move(closeConsumer),
        std::move(outputProgressConsumer));
}

IoUringTcpHubListenOutcome IoUringTcpConnectionHub::listen(
    gamenet::net::SocketFd listeningSocket,
    AcceptedConnectionFactory connectionFactory,
    ListenerStoppedConsumer stoppedConsumer) {
    return impl_->listen(
        listeningSocket,
        std::move(connectionFactory),
        std::move(stoppedConsumer));
}

IoUringTcpHubListenOutcome IoUringTcpConnectionHub::listenAndHandoff(
    gamenet::net::SocketFd listeningSocket,
    AcceptedSocketConsumer socketConsumer,
    ListenerStoppedConsumer stoppedConsumer) {
    return impl_->listenAndHandoff(
        listeningSocket,
        std::move(socketConsumer),
        std::move(stoppedConsumer));
}

IoUringTcpHubConnectOutcome IoUringTcpConnectionHub::connect(
    gamenet::net::SocketFd socket,
    const gamenet::net::InetAddress& peer,
    AcceptedConnectionFactory connectionFactory,
    ConnectStoppedConsumer stoppedConsumer) {
    return impl_->connect(
        socket,
        peer,
        std::move(connectionFactory),
        std::move(stoppedConsumer));
}

bool IoUringTcpConnectionHub::cancelConnect(
    IoUringOperationIdentity operation,
    IoUringTcpHubConnectCloseReason reason) {
    return impl_->cancelConnect(operation, reason);
}

bool IoUringTcpConnectionHub::stopListening() {
    return impl_->stopListening();
}

bool IoUringTcpConnectionHub::listening() const {
    return impl_->listening();
}

IoUringTcpHubListenerMetrics
IoUringTcpConnectionHub::listenerMetrics() const {
    return impl_->listenerMetrics();
}

IoUringTcpHubSendResult IoUringTcpConnectionHub::send(
    IoUringTcpConnectionIdentity connection,
    std::string_view payload) {
    return impl_->send(connection, payload);
}

IoUringTcpHubReadControlResult IoUringTcpConnectionHub::pauseRead(
    IoUringTcpConnectionIdentity connection) {
    return impl_->pauseRead(connection);
}

IoUringTcpHubReadControlResult IoUringTcpConnectionHub::resumeRead(
    IoUringTcpConnectionIdentity connection) {
    return impl_->resumeRead(connection);
}

bool IoUringTcpConnectionHub::shutdownConnection(
    IoUringTcpConnectionIdentity connection) {
    return impl_->shutdownConnection(connection);
}

bool IoUringTcpConnectionHub::closeConnection(
    IoUringTcpConnectionIdentity connection,
    IoUringTcpHubCloseReason reason) {
    return impl_->closeConnection(connection, reason);
}

bool IoUringTcpConnectionHub::stop() { return impl_->stop(); }

IoUringTcpHubPhase IoUringTcpConnectionHub::phase() const {
    return impl_->phase();
}

IoUringTcpConnectionHubMetrics IoUringTcpConnectionHub::metrics() const {
    return impl_->metrics();
}

std::shared_future<IoUringTcpConnectionHubStopSummary>
IoUringTcpConnectionHub::stopFuture() const {
    return impl_->stopFuture();
}

}  // namespace gamenet::experimental::io_uring
