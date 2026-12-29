// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Gateway.h"

#include <gamenet/core/net/Buffer.h>

#include <algorithm>
#include <any>
#include <functional>
#include <optional>
#include <set>
#include <utility>

namespace gateway {
using net::PostResult;
using gamenet::protocol::FrameStatus;

namespace {

constexpr auto castBytes = sizeof(std::uint32_t) + std::string_view("CAST old").size();

void fillBulk(std::string& payload) {
    payload.assign(bulkBytes, 'x');
    for (std::size_t i = 0; i < bulkBytes; i += blockBytes)
        payload[i] = static_cast<char>(i / blockBytes);
}

broadcast::DispatchLimits dispatchLimits(Options options) {
    if (options.isolation()) {
        return {.maxOutstandingTasksPerOwner = 2, .maxOutstandingBytesPerOwner = 24,
                .maxGlobalOutstandingBytes = 48, .lowPriorityOutstandingBytes = 48};
    }
    const auto stage = options.stage;
    if (stage != Stage::Dispatch && stage != Stage::Plan) return {};
    // Both casts occupy exactly one full reservation on each eligible owner.
    return {.maxOutstandingTasksPerOwner = 1, .maxOutstandingBytesPerOwner = castBytes,
            .maxGlobalOutstandingBytes = 2 * castBytes, .lowPriorityOutstandingBytes = castBytes};
}

}  // namespace

void Gateway::record(const char* stage, const session::SessionBinding& binding,
                     Id request, std::size_t bytes, std::thread::id thread) {
    std::printf("%s thread=%zu session=%llu transport=%llu generation=%llu request=%llu bytes=%zu\n",
                stage, std::hash<std::thread::id>{}(thread),
                static_cast<unsigned long long>(binding.sessionId()),
                static_cast<unsigned long long>(binding.transportId().value),
                static_cast<unsigned long long>(binding.generation()),
                static_cast<unsigned long long>(request), bytes);
}

// Only the connection owner mutates the input stream. After the login frame
// the framing scenario gathers one known burst, regardless of TCP read sizes.
struct Gateway::Stream {
    Endpoint endpoint;
    gamenet::protocol::PacketFramer framer{
        gamenet::protocol::PacketFramerOptions{.maxFramesPerPush = 2}};
    std::string burst;
    std::size_t gather{};
    bool first{true};
    bool closed{};
};

Gateway::Gateway(net::EventLoop& management, net::EventLoop& logic, Options options, TestGate& gate)
    : management_(management), logicOwner_(logic), options_(options), gate_(gate),
      sessions_(&management, {.idleTimeout = options.endurance ? 30s : options.continuous ? 5s : 1s,
                              .maxIdleExpirationsPerAdvance = options.isolation() ? 2U : 1024U}),
      router_(&management),
      dispatcher_(dispatchLimits(options), [this](const auto& metric) { checkBroadcastMetric(metric); }),
      encoder_(options.bulkOutput()
                   ? bulkBytes : gamenet::protocol::PacketFramer::kDefaultMaxPayloadBytes),
      server_(&management, net::InetAddress(options.port, true), "gateway", !options.instance) {
    management_.assertInLoopThread();
    if (options_.soak) {
        std::string payload;
        fillBulk(payload);
        soakFrame_ = encoder_.encode(payload).value();
        GW_CHECK(soakFrame_.size() == bulkBytes + 4);
    }
}

void Gateway::startLogic() {
    logicOwner_.assertInLoopThread();
    logicThread_ = std::this_thread::get_id();
    game::LogicLoopOptions limits{.tickInterval = 2ms, .maxCommandsPerTick = 2};
    if (options_.pressure == Pressure::LogicQueue) limits.queueLimits.maxCommands = 1;
    if (options_.isolation() || options_.burst) {
        limits.queueLimits = {.maxCommands = 4, .maxQueuedBytes = 64, .maxPayloadBytes = 32};
    }
    logic_ = std::make_unique<game::LogicLoop>(&logicOwner_, limits);
    logic_->setHandler([this](game::GameCommand command) {
        GW_CHECK(std::this_thread::get_id() == logicThread_);
        GW_CHECK(command.binding.tracked() && command.binding.isCurrent());
        ++handled_;
        const bool rejected = options_.pressure == Pressure::LogicQueue && handled_ > 1;
        if (options_.sessions) {
            GW_CHECK(command.requestId == handled_ + (handled_ > 4 ? 1 : 0));
        } else if (options_.isolation() || options_.burst) {
            GW_CHECK(command.requestId > lastHandler_);
            lastHandler_ = command.requestId;
        } else {
            GW_CHECK(command.requestId == handled_ + (options_.stage == Stage::Queued || rejected));
        }
        record("handler", command.binding, command.requestId, command.payload.size());
        if (queueGates_) {
            GW_CHECK(command.payload.starts_with("PING ") && command.binding.transportId().value <= 2);
            queueGates_->handling.pause();
        }
        if ((options_.churn || options_.sessions) && command.payload.starts_with("HOLD ")) {
            GW_CHECK(handlerGate_);
            auto gate = std::move(handlerGate_);
            gate->pause();
            GW_CHECK(!command.binding.isCurrent());
            ++revokedHandlers_;
            record("handler-return-revoked", command.binding, command.requestId, command.payload.size());
        }
        if (options_.stage == Stage::Handler && command.requestId == 1) {
            gate_.pause();
            GW_CHECK(!command.binding.isCurrent());
            record("handler-return-revoked", command.binding, command.requestId, command.payload.size());
        }
        if (options_.bulkOutput() && command.payload == "bulk") {
            if (!options_.soak) fillBulk(command.payload);
        } else if (!command.payload.starts_with("CAST ")) {
            command.payload = "REPLY " + command.payload;
        }
        return std::optional{std::move(command)};
    });
    logic_->setOutputCallback([this](game::GameCommand command) {
        logicOwner_.assertInLoopThread();
        GW_CHECK(management_.executor().post([this, command = std::move(command)]() mutable {
            output(std::move(command));
        }) == PostResult::Accepted);
        if (queueGates_) {
            auto gate = std::move(queueGates_);
            gate->posted.pause();
        }
    });
    logic_->start();
}

net::InetAddress Gateway::start() {
    management_.assertInLoopThread();
    GW_CHECK(logic_->running());
    running_ = true;
    server_.setThreadNum(2);
    server_.setThreadInitCallback([this](net::EventLoop* worker) {
#ifdef GATEWAY_RECOVERY_STORAGE
        if (options_.endurance) recovery_storage::markResident();
#endif
        worker->assertInLoopThread();
        GW_CHECK(worker != &management_ && worker != &logicOwner_);
        const auto slot = workersStarted_.fetch_add(1);
        GW_CHECK(slot < workerExits_.size());
        workerExits_[slot].set_value_at_thread_exit();
    });
    if (options_.bulkOutput()) configurePressure();
    if (options_.instance || options_.endurance) {
        server_.setConnectionBackpressureOptions({.lowWaterMarkBytes = 256, .highWaterMarkBytes = 512,
                                                 .hardLimitBytes = 1024, .maxInputBufferBytes = 1024});
    }
    server_.setAdmissionOptions({.maxConnections = options_.burst ? 9U : 0U, .unauthenticatedTimeout = 15s});
    server_.setConnectionCallback([this](const auto& conn) { connectionChanged(conn); });
    server_.setMessageCallback([this](const auto& conn, net::Buffer* input) {
        conn->getLoop()->assertInLoopThread();
        auto stream = std::any_cast<std::shared_ptr<Stream>>(conn->getContext());
        auto bytes = input->retrieveAllAsString();
        std::printf("read transport=%llu bytes=%zu\n",
                    static_cast<unsigned long long>(stream->endpoint->id().value), bytes.size());
        if (stream->gather != 0) {
            stream->burst.append(bytes);
            GW_CHECK(stream->burst.size() <= stream->gather);
            if (stream->burst.size() < stream->gather) return;
            stream->gather = 0;
            bytes = std::move(stream->burst);
        }
        decode(stream, bytes);
    });
    server_.start();
    if (options_.continuous) {
        static std::atomic<unsigned> starts{0};
        GW_CHECK(++starts == 1);
        std::printf("ol server starts=1 port=%u\n", static_cast<unsigned>(server_.listenAddress().port()));
    }
    return server_.listenAddress();
}

void Gateway::connectionChanged(const net::TcpConnectionPtr& conn) {
    conn->getLoop()->assertInLoopThread();
    const auto owner = std::this_thread::get_id();
    GW_CHECK(!management_.isInLoopThread() && owner != logicThread_);
    if (conn->connected()) {
        const Id id = nextId_++;
        if (options_.tcpClients) {
            GW_CHECK(id <= (options_.instance ? (options_.instance == 1 ? 4U : 1U) :
                            options_.burst ? 30U : options_.recovery || options_.sessions ? 5U : 2U));
            std::printf("%s accepted transport=%llu port=%u thread=%zu\n", options_.clientStage(),
                        static_cast<unsigned long long>(id), static_cast<unsigned>(conn->peerAddress().port()),
                        std::hash<std::thread::id>{}(owner));
        }
        GW_CHECK(!options_.continuous || options_.churn || options_.sustainedOutput() || id <= 2);
        if (options_.bulkOutput()) conn->setSendBufferSize(16 * 1024);
        auto stream = std::make_shared<Stream>();
        stream->endpoint = std::make_shared<transport::TcpTransportEndpoint>(
            transport::TransportSessionId{id}, conn);
        conn->setContext(stream);
        GW_CHECK(management_.executor().post(
            [this, id, owner, endpoint = stream->endpoint, weak = std::weak_ptr(conn)] {
                management_.assertInLoopThread();
                if (options_.burst) {
                    // The other worker can publish a larger id first.
                    GW_CHECK(owners_.size() < 13 && clients_.size() < 9);
                } else if (options_.churn || options_.sustainedOutput()) {
                    GW_CHECK(owners_.size() < (options_.soak ? 42U : options_.isolation() ? 11U : 6U));
                    GW_CHECK(id == retired_ + owners_.size() + 1);
                    std::printf("ol connected=%llu owner=%zu\n", static_cast<unsigned long long>(id),
                                std::hash<std::thread::id>{}(owner));
                }
                GW_CHECK(owners_.emplace(id, owner).second);
                auto [position, inserted] = clients_.try_emplace(id);
                GW_CHECK(inserted);
                position->second.endpoint = endpoint;
                position->second.connection = weak;
                connections_.push_back(weak);
                endpoints_.push_back(endpoint);
                if (options_.resources) trackResources();
            }) == PostResult::Accepted);
    } else {
        auto stream = std::any_cast<std::shared_ptr<Stream>>(conn->getContext());
        stream->closed = true;
        if (options_.bulkOutput()) {
            checkDrainedConnection(conn, stream->endpoint->id().value);
        }
        GW_CHECK(management_.executor().post([this, id = stream->endpoint->id().value, owner,
                                             info = conn->closeInfo()] {
            GW_CHECK(owners_.at(id) == owner);
            disconnect(id, info);
        }) == PostResult::Accepted);
    }
}

void Gateway::decode(const std::shared_ptr<Stream>& stream, std::string_view bytes) {
    auto executor = stream->endpoint->ownerExecutor();
    GW_CHECK(executor.isInOwnerThread());
    if (stream->closed || !running_) return;
    auto result = stream->framer.push(bytes);
    GW_CHECK(result.status == FrameStatus::NeedMoreData ||
             result.status == FrameStatus::FramesReady ||
             result.status == FrameStatus::BudgetExhausted);
    if (stream->first && !result.frames.empty()) {
        stream->first = false;
        stream->gather = options_.burstBytes;
    }
    const auto id = stream->endpoint->id().value;
    const auto buffered = stream->framer.bufferedBytes();
    const bool continuation = bytes.empty();
    const auto post = management_.executor().post(
        [this, id, buffered, continuation, frames = std::move(result.frames)]() mutable {
            management_.assertInLoopThread();
            if (auto it = clients_.find(id); it != clients_.end()) it->second.buffered = buffered;
            if (options_.resources) peaks_.framing = std::max(peaks_.framing, buffered);
            if (!options_.continuous && !options_.burst && !options_.endurance) {
                if (continuation) ++seen_.continuations[id];
                if (!frames.empty()) seen_.batches[id].push_back(frames.size());
            }
            for (auto& frame : frames) receive(id, std::move(frame));
        });
    GW_CHECK(post == PostResult::Accepted);
    if (result.needsContinuation) {
        GW_CHECK(executor.post([this, stream] { decode(stream, {}); }) == PostResult::Accepted);
    }
}

void Gateway::clearPending(Client& client) {
    if (client.timer.valid()) {
        GW_CHECK(management_.tryCancel(client.timer) == PostResult::Accepted);
        client.timer = {};
        ++seen_.cancelled;
    }
    client.pending.clear();
    client.bytes = 0;
}

void Gateway::disconnect(Id id, std::optional<net::TcpConnectionCloseInfo> info) {
    management_.assertInLoopThread();
    auto& client = clients_.at(id);
    if (options_.instance == 1) {
        GW_CHECK(!running_ && info && info->reason == net::TcpConnectionCloseReason::GracefulShutdown);
        GW_CHECK(!client.timer.valid() && !client.buffered && client.pending.empty());
        GW_CHECK(client.phase == Phase::Closing && !sessions_.findByTransport({id}));
        GW_CHECK(id == 4 ? !client.binding.tracked() : client.binding.tracked() && !client.binding.isCurrent());
        std::printf("cr5 server-down transport=%llu reason=GracefulShutdown\n", static_cast<unsigned long long>(id));
        clients_.erase(id);
        ++seen_.disconnected;
        return;
    }
    if (options_.burst) {
        GW_CHECK(info && running_);
        burstClosed(id, client, *info);
        clients_.erase(id);
        ++seen_.disconnected;
        return;
    }
    if (options_.sessions && client.phase == Phase::Closing) {
        GW_CHECK(running_ && info && info->reason == net::TcpConnectionCloseReason::ForcedShutdown);
        GW_CHECK(client.binding.tracked() && !client.binding.isCurrent() && !sessions_.findByTransport({id}));
        GW_CHECK(!client.buffered && client.pending.empty() && !client.timer.valid());
        GW_CHECK((id == 2 || id == 3) && late_.emplace(id, client.binding).second);
        record("deferred-offline", client.binding, 0, 0);
        clients_.erase(id);
        ++seen_.disconnected;
        return;
    }
    if (options_.tcpClients) {
        GW_CHECK(running_ && info && info->reason == net::TcpConnectionCloseReason::PeerEof);
        GW_CHECK(client.phase == Phase::Online && client.binding.tracked() && client.binding.isCurrent());
        GW_CHECK(!client.buffered && client.pending.empty());
        record("peer-eof", client.binding, 0, 0);
    }
    clearPending(client);
    const bool old = original_.tracked() && original_.transportId().value == id;
    if (old) GW_CHECK(client.phase == Phase::Closing);
    if (options_.soak && id > 8) {
        GW_CHECK(info && running_ && !client.buffered && client.binding.tracked());
        using Reason = net::TcpConnectionCloseReason;
        if (!client.binding.isCurrent()) {
            GW_CHECK(client.phase == Phase::Closing && info->reason == Reason::ForcedShutdown);
            record("old-close", client.binding, 0, 0);
        } else if (client.player == "reset") {
            GW_CHECK(info->reason == Reason::Reset && info->nativeError != 0);
            record("reset", client.binding, 0, 0);
        } else {
            GW_CHECK(info->reason == Reason::PeerEof);
            record("peer-eof", client.binding, 0, 0);
        }
        retireBinding(id, client.binding);
    } else if (options_.churn && id > 2) {
        GW_CHECK(info && running_);
        guestClosed(id, client, *info);
    } else if (options_.isolation() && id > 2) {
        GW_CHECK(info && running_);
        checkPressureClose(id, client, *info);
    } else if (old && options_.rebindUnderPressure()) {
        // Delay only the application notification until stop admission.
        // Neither the original connection nor its endpoint is retained.
        GW_CHECK(running_ && !deferredOffline_ && !client.binding.isCurrent());
        deferredOffline_ = client.binding;
        record("deferred-offline", client.binding, 0, 0);
    } else {
        retireBinding(id, client.binding);
    }
    clients_.erase(id);
    ++seen_.disconnected;
}

void Gateway::retireBinding(Id id, const session::SessionBinding& binding) {
    management_.assertInLoopThread();
    // An untracked binding permits unbound traffic, so isCurrent() alone
    // cannot distinguish a pending attempt from an indexed session.
    const bool online = binding.tracked() && binding.isCurrent();
    GW_CHECK(static_cast<bool>(sessions_.findByTransport({id})) == online);
    const bool replaced = original_.tracked() && original_.transportId().value == id;
    Clock::time_point activity{};
    if (replaced) {
        GW_CHECK(!online && binding.tracked() && binding.transportId().value == id);
        checkReplacement();
        activity = sessions_.findByTransport(replacement_.transportId())->lastActivity();
        // CR0: rejection alone cannot prove the survivor's idle clock was untouched.
        GW_CHECK(!sessions_.heartbeat({id}, activity + 1s));
    }
    GW_CHECK(sessions_.offline({id}) == online);
    GW_CHECK(!binding.tracked() || !binding.isCurrent());
    GW_CHECK(!sessions_.findByTransport({id}));
    if (replaced) {
        checkReplacement();
        GW_CHECK(sessions_.findByTransport(replacement_.transportId())->lastActivity() == activity);
        ++seen_.lateDisconnects;
        record("late-offline-ignored", binding, 0, 0);
    }
}

void Gateway::receive(Id id, std::string frame) {
    auto& client = clients_.at(id);
    if (client.phase == Phase::Closing || !running_) return;
    if (client.phase == Phase::Waiting) {
        GW_CHECK(frame.starts_with("JOIN ") && frame.size() > 5);
        client.player = frame.substr(5);
        players_.push_back(client.player);
        client.phase = Phase::Binding;
        if (waiting_) {
            GW_CHECK(options_.burst && waiting_->size() < 6 && !sessions_.findByPlayer(client.player));
            waiting_->push_back(id);
            std::printf("cr4 waiting player=%s transport=%llu\n", client.player.c_str(), static_cast<unsigned long long>(id));
            return;
        }
        const bool replacing = (options_.stage != Stage::None || options_.churn) &&
                               sessions_.findByPlayer(client.player);
        if (replacing && options_.stage == Stage::Queued) {
            GW_CHECK(logicOwner_.executor().post([this] {
                logicOwner_.assertInLoopThread();
                gate_.pause();
            }) == PostResult::Accepted);
        }
        if (options_.holdBinding || replacing || (options_.instance == 1 && client.player == "pending")) {
            // Retain a capture only through the timer. Its weak witness must
            // expire on every disconnect, rejection and successful release.
            auto witness = std::make_shared<int>(0);
            timers_.push_back(witness);
            client.timer = management_.runAfter(10s, [witness] {
                GW_CHECK(false && "binding did not terminate");
            });
            if (options_.instance) {
                GW_CHECK(id == 4 && client.timer.valid() && !sessions_.findByPlayer(client.player));
                std::printf("cr5 waiting player=pending transport=4 timers=1\n");
            }
        } else {
            GW_CHECK(finishBinding(id));
        }
    } else if (client.phase == Phase::Binding) {
        if (client.pending.size() == Client::maxFrames ||
            frame.size() > Client::maxBytes - client.bytes) {
            if (client.pending.size() == Client::maxFrames) ++seen_.frameLimit;
            else ++seen_.byteLimit;
            client.phase = Phase::Closing;
            clearPending(client);
            GW_CHECK(client.endpoint->requestClose(transport::CloseReason::Overloaded) ==
                     gamenet::DispatchResult::Accepted);
            return;
        }
        client.bytes += frame.size();
        client.pending.push_back(std::move(frame));
    } else if (options_.sessions && frame == "JOIN alice") {
        beginRefresh(client);
    } else {
        submit(client, std::move(frame));
    }
}

bool Gateway::finishBinding(Id id) {
    management_.assertInLoopThread();
    const auto found = clients_.find(id);
    if (!running_ || found == clients_.end() || found->second.phase != Phase::Binding ||
        !found->second.endpoint->isOpen()) {
        ++seen_.stale;
        return false;
    }
    auto& client = found->second;
    auto connection = client.connection.lock();
    GW_CHECK(connection);
    const auto previous = sessions_.findByPlayer(client.player);
    if (options_.isolation() || options_.recovery) GW_CHECK(!previous);
    const auto prior = previous ? previous->binding() : session::SessionBinding{};
    if (previous && !options_.churn && !options_.soak && !options_.sessions && !options_.burst) {
        GW_CHECK(!original_.tracked() && observe().readyToReplace);
        // The manager reuses PlayerSession. Preserve its original value
        // before authenticate changes the view and requests TCP close.
        original_ = prior;
        GW_CHECK(original_.tracked() && original_.isCurrent());
        record("replace", original_, 0, 0);
        if (options_.stage == Stage::Dispatch) checkReservation();
    }
    if (options_.continuous) now_ = Clock::now();
    auto bound = sessions_.authenticate(client.player, client.endpoint, now_);
    GW_CHECK(bound.dispatch == gamenet::DispatchResult::Accepted);
    GW_CHECK(bound.session);
    GW_CHECK(bound.status == (previous ? session::AuthenticateStatus::Rebound
                                       : session::AuthenticateStatus::Created));
    GW_CHECK(server_.tryMarkConnectionAuthenticated(connection) == PostResult::Accepted);
    client.binding = bound.session->binding();
    GW_CHECK(client.binding.tracked() && client.binding.isCurrent());
    record("bound", client.binding, 0, 0);
    GW_CHECK(sessions_.findByPlayer(client.player) == bound.session);
    GW_CHECK(sessions_.findByTransport({id}) == bound.session);
    client.phase = Phase::Online;
    if (options_.burst) {
        burstBound(client, prior);
    } else if (options_.sessions) {
        sessionBound(client, prior);
    } else if (options_.churn && id > 2) {
        guestBound(client, prior);
    } else if (options_.soak && id > 8) {
        guestSessions_.push_back(bound.session);
        if (previous) {
            GW_CHECK(client.player == "swap" && !prior.isCurrent());
            GW_CHECK(prior.sessionId() == client.binding.sessionId());
            GW_CHECK(prior.generation() < client.binding.generation());
            GW_CHECK(!sessions_.findByTransport(prior.transportId()));
            clients_.at(prior.transportId().value).phase = Phase::Closing;
            record("superseded", prior, 0, 0);
            record("rebound", client.binding, 0, 0);
            ++rebounds_;
        }
    } else if (options_.isolation() && id > 2) {
        guestSessions_.push_back(bound.session);
    } else if (previous) {
        clients_.at(original_.transportId().value).phase = Phase::Closing;
        replacement_ = client.binding;
        checkReplacement();
        record("rebound", replacement_, 0, 0);
        if (options_.stage == Stage::Dispatch) checkReservation();
    }
    ++seen_.bound;
    if (options_.resources) trackResources();
    auto pending = std::move(client.pending);
    clearPending(client);
    reply(client, "JOINED " + client.player);
    for (auto& payload : pending) submit(client, std::move(payload));
    return true;
}

void Gateway::checkReplacement() const {
    management_.assertInLoopThread();
    GW_CHECK(!original_.isCurrent() && replacement_.tracked() && replacement_.isCurrent());
    GW_CHECK(original_.sessionId() == replacement_.sessionId());
    GW_CHECK(original_.generation() < replacement_.generation());
    GW_CHECK(original_.transportId() != replacement_.transportId());
    GW_CHECK(!sessions_.findByTransport(original_.transportId()));
    const auto current = sessions_.findByTransport(replacement_.transportId());
    GW_CHECK(current && current == sessions_.findByPlayer("alice"));
    GW_CHECK(current->binding().generation() == replacement_.generation());
    GW_CHECK(current->endpoint() == clients_.at(replacement_.transportId().value).endpoint);
    GW_CHECK(sessions_.size() == 2);
}

void Gateway::resumeManagement() {
    checkReplacement();
    if (heldOutput_) {
        auto command = std::move(*heldOutput_);
        heldOutput_.reset();
        consume(std::move(command));
    } else {
        GW_CHECK(heldPlan_);
        auto plan = std::move(*heldPlan_);
        heldPlan_.reset();
        dispatch(std::move(plan));
    }
}

void Gateway::submit(Client& client, std::string payload) {
    if (options_.continuous || options_.endurance) {
        now_ = Clock::now();
        if (options_.churn) sweepGuest();
        else if (expiring_) {
            const auto current = sessions_.findByTransport(client.endpoint->id());
            GW_CHECK(current && current->transportId().value <= 2 && now_ - current->lastActivity() < 5s);
        }
        else GW_CHECK(sessions_.expireIdle(now_) == 0);
    }
    GW_CHECK(client.binding.isCurrent() && sessions_.heartbeat(client.endpoint->id(), now_));
    if (options_.continuous && payload.starts_with("PING ")) {
        const auto current = sessions_.findByTransport(client.endpoint->id());
        GW_CHECK(current && current->lastActivity() == now_);
        record("heartbeat", client.binding, seen_.submitted + seen_.queueFull + 1, payload.size());
    }
    game::GameCommand command;
    command.sessionId = client.binding.sessionId();
    command.transportId = client.endpoint->id();
    command.binding = client.binding;
    const Id request = seen_.submitted + seen_.queueFull + 1;
    if (options_.tcpClients) {
        const auto current = sessions_.findByTransport(command.transportId);
        GW_CHECK(current && current == sessions_.findByPlayer(client.player));
        GW_CHECK(current->binding().generation() == command.binding.generation());
        GW_CHECK(current->lastActivity() == now_);
        const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(current->lastActivity() - epoch_);
        std::printf("%s command player=%s transport=%llu request=%llu activity=%lld payload=%s\n",
                    options_.clientStage(), client.player.c_str(), static_cast<unsigned long long>(command.transportId.value),
                    static_cast<unsigned long long>(request), static_cast<long long>(age.count()), payload.c_str());
    }
    command.requestId = request;
    command.payload = std::move(payload);
    const auto bytes = command.payload.size();
    const auto result = logic_->submit(std::move(command));
    if (result == game::SubmitResult::QueueFull) {
        if (options_.isolation() || options_.burst) {
            GW_CHECK(client.player == "excess");
        } else {
            GW_CHECK(options_.pressure == Pressure::LogicQueue && request == 2);
            GW_CHECK(client.player == "rejected" && seen_.queueFull == 0);
        }
        ++seen_.queueFull;
        client.phase = Phase::Closing;
        GW_CHECK(client.endpoint->requestClose(transport::CloseReason::Overloaded) ==
                 gamenet::DispatchResult::Accepted);
        record("QueueFull-close", client.binding, request, bytes);
        return;
    }
    GW_CHECK(result == game::SubmitResult::Accepted);
    ++seen_.submitted;
    if (options_.resources) trackResources();
    record("admitted", client.binding, request, bytes);
}

void Gateway::output(game::GameCommand command) {
    management_.assertInLoopThread();
    GW_CHECK(running_ && command.binding.tracked());
    ++seen_.outputs;
    const bool logicDrop = options_.stage == Stage::Queued || options_.stage == Stage::Handler;
    const bool rejected = options_.pressure == Pressure::LogicQueue && seen_.outputs > 1;
    const auto skipped = options_.churn ? logic_->queueSnapshot().droppedStale
                                        : static_cast<std::size_t>(logicDrop || rejected);
    if (options_.sessions) {
        GW_CHECK(command.requestId == seen_.outputs + (seen_.outputs > 3 ? 2 : 0));
    } else if (options_.isolation() || options_.burst) {
        GW_CHECK(command.requestId > lastOutput_);
        lastOutput_ = command.requestId;
    } else {
        GW_CHECK(command.requestId == seen_.outputs + skipped);
    }
    record("output", command.binding, command.requestId,
           options_.soak && command.payload == "bulk" ? bulkBytes : command.payload.size());
    if (options_.instance && (options_.instance == 1 || command.requestId == 1)) {
        GW_CHECK(command.binding.isCurrent() && reserved_.size() < 2);
        reserved_.push_back(std::move(command));
        return;
    }
    if (options_.burst && command.payload.starts_with("REPLY PING full/")) {
        GW_CHECK(command.transportId.value <= 2 && reserved_.size() < 2);
        record("cr4 reserved", command.binding, command.requestId, command.payload.size());
        reserved_.push_back(std::move(command));
        return;
    }
    if ((options_.stage == Stage::Management && command.requestId == 1) ||
        (options_.sessions && (command.requestId == 2 || command.requestId == 8))) {
        GW_CHECK(command.binding.isCurrent() && !heldOutput_);
        heldOutput_ = std::move(command);
        return;
    }
    consume(std::move(command));
}

void Gateway::consume(game::GameCommand command) {
    management_.assertInLoopThread();
    if (!command.binding.isCurrent()) {
        if (options_.sessions) {
            GW_CHECK(command.requestId == 2 && command.transportId.value == 2);
        } else {
            GW_CHECK(options_.stage == Stage::Management && command.requestId == 1);
            GW_CHECK(command.transportId == original_.transportId());
        }
        record("management-drop", command.binding, command.requestId, command.payload.size());
        ++seen_.managementDrops;
        return;
    }
    const auto current = sessions_.findByTransport(command.transportId);
    GW_CHECK(current && current->sessionId() == command.sessionId);
    GW_CHECK(current->binding().generation() == command.binding.generation());
    if (command.payload.starts_with("CAST ")) fanout(std::move(command.payload));
    else reply(clients_.at(command.transportId.value), std::move(command.payload), command.requestId);
}

void Gateway::reply(const Client& client, std::string payload, Id request) {
    const bool reference = options_.soak && payload == "bulk";
    auto encoded = reference ? std::optional<std::string>(std::in_place) : encoder_.encode(payload);
    GW_CHECK(encoded);
    const auto executor = client.endpoint->ownerExecutor();
    if (options_.holdReply(request)) {
        GW_CHECK(executor.post([this, executor] {
            GW_CHECK(executor.isInOwnerThread());
            gate_.pause();
        }) == PostResult::Accepted);
    }
    const auto post = executor.post(
        [this, endpoint = client.endpoint, binding = client.binding, request, reference,
         owned = std::move(*encoded)] {
            const std::string_view frame = reference ? std::string_view(soakFrame_) : std::string_view(owned);
            GW_CHECK(endpoint->ownerExecutor().isInOwnerThread());
            GW_CHECK(running_ && binding.tracked() && binding.transportId() == endpoint->id());
            if (!binding.isCurrent()) {
                GW_CHECK(options_.holdReply(request));
                if (options_.sessions) GW_CHECK(endpoint->isOpen());
                record("owner-drop", binding, request, frame.size());
                ++ownerDrops_;
                return;
            }
            if (options_.bulkOutput() && frame.size() > bulkBytes) {
                // One frame, many bounded sends. A single large WSASend can
                // complete before the peer has drained its receive buffer.
                std::size_t segment = blockBytes;
#ifdef _WIN32
                // Group the original wire blocks into four independent
                // Windows sends plus the four-byte tail. Keep short GW
                // cases exercising the fine-grained queue.
                if (options_.sustainedOutput()) segment = batchBytes;
#ifdef GATEWAY_ALLOCATION_PROBE
                if (options_.resources) {
                    segment = probe::segment();
                    probe::beginBulk();
                }
#endif
#endif
                std::string_view remaining(frame);
                while (!remaining.empty()) {
                    const auto chunk = remaining.substr(0, segment);
#ifdef GATEWAY_ALLOCATION_PROBE
                    if (options_.resources && chunk.size() == segment) probe::enterSend();
#endif
                    GW_CHECK(endpoint->send(chunk) == transport::EndpointResult::Accepted);
#ifdef GATEWAY_ALLOCATION_PROBE
                    if (options_.resources && chunk.size() == segment) probe::leaveSend();
#endif
                    remaining.remove_prefix(chunk.size());
                }
            } else {
                GW_CHECK(endpoint->send(frame) == transport::EndpointResult::Accepted);
            }
            record("send-accepted", binding, request, frame.size());
            ++sent_;
        });
    GW_CHECK(post == PostResult::Accepted);
    if (options_.holdReply(request)) {
        record("reply-queued", client.binding, request, payload.size());
    }
}

void Gateway::fanout(std::string payload) {
    std::vector<broadcast::BroadcastTarget> targets;
    for (const auto& [id, client] : clients_) {
        const auto current = sessions_.findByTransport({id});
        if (current) targets.emplace_back(current->endpoint(), current->binding());
    }
    auto encoded = encoder_.encode(payload);
    GW_CHECK(encoded && targets.size() == options_.targets());
    auto plan = router_.route(std::make_shared<const std::string>(std::move(*encoded)), targets);
    GW_CHECK(plan.accepted() == options_.targets() && plan.batchCount() == 2 && plan.dropped() == 0);
    if (options_.sessions && progress_.empty()) {
        GW_CHECK(gate_.entered() && beforeRefresh_.isCurrent() && beforeRefresh_.tracked());
        heldOwner_ = sessions_.findByPlayer("alice")->endpoint()->ownerExecutor().id();
        heldBytes_ = plan.payload()->size();
    }
    if (options_.stage == Stage::Plan || options_.stage == Stage::Dispatch) {
        GW_CHECK(plan.payload()->size() == castBytes);
        if (!progress_.empty()) {
            GW_CHECK(progress_.size() == 1 && progress_.front()->snapshot().complete);
            checkBudgetEmpty(true, options_.stage == Stage::Plan ? 1U : 2U);
        }
    }
    if (progress_.empty() && options_.stage == Stage::Plan) {
        GW_CHECK(!heldPlan_ && dispatcher_.outstanding().tasks == 0);
        heldPlan_ = std::move(plan);
        std::printf("retained plan targets=2 scheduled=0\n");
        return;
    }
    if (progress_.empty() && options_.stage == Stage::Dispatch) {
        const auto executor = sessions_.findByPlayer("alice")->endpoint()->ownerExecutor();
        heldOwner_ = executor.id();
        heldBytes_ = plan.payload()->size();
        GW_CHECK(executor.post([this, executor] {
            GW_CHECK(executor.isInOwnerThread());
            gate_.pause();
        }) == PostResult::Accepted);
    }
    dispatch(std::move(plan));
}

void Gateway::dispatch(broadcast::BroadcastPlan plan) {
    management_.assertInLoopThread();
    GW_CHECK(!options_.continuous || progress_.empty());
    const auto immediate = progress_.empty() && options_.stage == Stage::Plan ? 1U : 0U;
    auto result = dispatcher_.dispatch(std::move(plan));
    if (seed_) {
        GW_CHECK(options_.isolation() && result.progress && result.droppedEndpoints == 1);
        GW_CHECK(result.scheduledTasks == 1 && result.scheduledEndpoints == 1);
        GW_CHECK(result.reasonCount(broadcast::BroadcastReason::OwnerOutstandingByteLimit) == 1);
        progress_.push_back(std::move(result.progress));
        if (options_.resources) trackResources();
        return;
    }
    GW_CHECK(result.scheduledEndpoints == options_.targets() - immediate && result.scheduledTasks == 2 - immediate);
    GW_CHECK(result.droppedEndpoints == immediate && result.progress);
    GW_CHECK(result.reasonCount(broadcast::BroadcastReason::OfflineSession) == immediate);
    progress_.push_back(std::move(result.progress));
    if (options_.resources) trackResources();
}

void Gateway::checkReservation() const {
    // Bob's task has finished. Only Alice's original network owner is paused.
    const auto p = progress_.front()->snapshot();
    GW_CHECK(!p.complete && p.scheduledEndpoints == 2 && p.acceptedEndpoints == 1);
    GW_CHECK(p.droppedEndpoints == 0 && p.outstandingTasks == 1 && p.outstandingBytes == heldBytes_);
    const auto stats = dispatcher_.outstandingStats();
    GW_CHECK(stats.global.tasks == 1 && stats.global.bytes == heldBytes_ && stats.owners.size() == 2);
    bool found = false;
    for (const auto& owner : stats.owners) {
        const bool held = owner.ownerId == heldOwner_;
        GW_CHECK(owner.tasks == (held ? 1U : 0U) && owner.bytes == (held ? heldBytes_ : 0U));
        found |= held;
    }
    GW_CHECK(found);
    std::printf("reserved owner=%llu tasks=1 bytes=%zu\n",
                static_cast<unsigned long long>(heldOwner_), heldBytes_);
}

void Gateway::checkBroadcastMetric(const broadcast::BroadcastMetric& metric) {
    const auto owner = std::this_thread::get_id();
    GW_CHECK(management_.executor().post([this, owner, metric] {
        const auto id = metric.transportId.value;
        if (metric.event == broadcast::BroadcastMetricEvent::Dropped) {
            if (options_.isolation()) {
                GW_CHECK(seed_ && id == 1 && management_.isInLoopThread() && owner == std::this_thread::get_id());
                GW_CHECK(metric.reason == broadcast::BroadcastReason::OwnerOutstandingByteLimit);
                record("OwnerOutstandingByteLimit", clients_.at(id).binding, ++byteRejects_, metric.payloadBytes);
                return;
            }
            GW_CHECK(metric.reason == broadcast::BroadcastReason::OfflineSession);
            const auto& revoked = options_.sessions ? beforeRefresh_ : original_;
            GW_CHECK(revoked.tracked() && revoked.transportId().value == id && !revoked.isCurrent());
            const bool queued = options_.stage == Stage::Dispatch || options_.sessions;
            GW_CHECK(queued || options_.stage == Stage::Plan);
            GW_CHECK(owner == (queued ? owners_.at(id) : std::this_thread::get_id()));
            GW_CHECK(scheduled_[id] == (queued ? 1U : 0U) && delivered_[id] == 0);
            ++seen_.offlineTargets;
            GW_CHECK(metric.payloadBytes == castBytes);
            record("OfflineSession", revoked, 1, metric.payloadBytes, owner);
            return;
        }
        GW_CHECK(owners_.at(id) == owner && metric.reason == broadcast::BroadcastReason::None);
        const auto lost = options_.sessions && id == 4 ? seen_.offlineTargets : 0U;
        if (metric.event == broadcast::BroadcastMetricEvent::Scheduled) {
            ++scheduled_[id];
            GW_CHECK(scheduled_[id] == delivered_[id] + lost + 1);
        } else {
            GW_CHECK(metric.event == broadcast::BroadcastMetricEvent::Sent);
            ++delivered_[id];
            GW_CHECK(delivered_[id] + lost == scheduled_[id]);
            std::printf("broadcast-accepted transport=%llu sequence=%zu bytes=%zu\n",
                        static_cast<unsigned long long>(id), delivered_[id], metric.payloadBytes);
        }
    }) == PostResult::Accepted);
}

Observations Gateway::observe() const {
    management_.assertInLoopThread();
    auto result = seen_;
    result.connections = clients_.size();
    result.baseConnections = server_.connectionCount();
    result.online = sessions_.size();
    const auto queue = logic_->queueSnapshot();
    result.queueDepth = queue.depth;
    result.queueBytes = queue.queuedBytes;
    result.unicasts = sent_.load();
    result.highWater = highWater_.load();
    // Receipt of the login reply may precede IOCP write completion. Each
    // scope releases independently, even when no capacity limit is set.
    const auto memory = server_.outputMemoryStats();
    if (options_.bulkOutput()) GW_CHECK(memory.global);
    result.pendingScopes = (memory.server.pendingBytes != 0) +
                           (memory.global && memory.global->pendingBytes != 0);
    for (const auto& loop : memory.loops) result.pendingScopes += loop.pendingBytes != 0;
    result.logicDrops = queue.droppedStale;
    result.ownerDrops = ownerDrops_.load();
    result.waiting = waiting_ ? waiting_->size() : 0;
    result.reserved = reserved_.size();
    result.gateEntered = gate_.entered();
    result.outstandingTasks = dispatcher_.outstanding().tasks;
    for (const auto& progress : progress_) {
        if (progress->snapshot().complete) ++result.completedBroadcasts;
    }
    if (options_.sessions && result.gateEntered && progress_.size() == 1) {
        // Global release, progress accounting and the M metric are separate turns.
        const auto p = progress_.front()->snapshot();
        result.readyToReplace = result.outstandingTasks == 1 && p.outstandingTasks == 1 &&
                                p.outstandingBytes == heldBytes_ && p.acceptedEndpoints == 1 &&
                                delivered_.contains(1) && delivered_.at(1) == 1;
    }
    const auto beforeRebind = options_.rebindUnderPressure() ? 2U : 1U;
    if (!original_.tracked() && seen_.submitted == beforeRebind) {
        switch (options_.stage) {
        case Stage::Queued:
            result.readyToReplace = result.gateEntered && queue.depth == 1 &&
                                    queue.queuedBytes == std::string_view("old").size();
            break;
        case Stage::Handler:
            result.readyToReplace = result.gateEntered && queue.depth == 0 && seen_.outputs == 0;
            break;
        case Stage::Management:
            result.readyToReplace = heldOutput_.has_value() &&
                                    (!options_.rebindUnderPressure() || result.highWater == 1);
            break;
        case Stage::Owner:
            // This management snapshot runs after reply() checked post admission.
            result.readyToReplace = result.gateEntered && seen_.outputs == 1;
            break;
        case Stage::Plan:
            result.readyToReplace = heldPlan_.has_value() && progress_.empty();
            break;
        case Stage::Dispatch:
            result.readyToReplace = result.gateEntered && progress_.size() == 1 &&
                                    progress_.front()->snapshot().outstandingTasks == 1;
            break;
        case Stage::None: break;
        }
    }
    for (const auto& [id, client] : clients_) {
        if (client.phase == Phase::Binding) result.attempt = id;
        result.buffered += client.buffered;
        if (client.phase == Phase::Online) {
            if (auto conn = client.connection.lock()) result.pendingScopes += conn->pendingOutputBytes() != 0;
        }
        result.pendingFrames += client.pending.size();
        result.pendingBytes += client.bytes;
    }
    return result;
}

// Each checkpoint follows the last expected receipt
// or cancellation and precedes the next request. No owner waits for another.
bool Gateway::onlineSettled(std::size_t live, std::size_t retired) {
    management_.assertInLoopThread();
    GW_CHECK(running_ && workersStarted_ == workerExits_.size());
    const auto s = observe();
    const auto admission = server_.admissionStats();
    if (s.connections != live || s.baseConnections != live || s.online != live ||
        s.disconnected != retired || admission.activeConnections != live ||
        admission.authenticated != s.bound || s.pendingScopes || s.buffered ||
        s.pendingFrames || s.pendingBytes || s.queueDepth || s.queueBytes ||
        s.submitted != s.outputs + (options_.churn || options_.sessions ? s.logicDrops : 0) ||
        s.completedBroadcasts != seen_.completedBroadcasts + progress_.size() ||
        s.unicasts + s.completedBroadcasts + s.managementDrops + s.ownerDrops !=
            s.bound + refreshes_ + s.outputs) return false;

    const auto budgets = dispatcher_.outstandingStats();
    GW_CHECK(budgets.global.accepting && logic_->queueSnapshot().accepting);
    if (budgets.global.tasks || budgets.global.bytes) return false;
    for (const auto& owner : budgets.owners) {
        if (owner.tasks || owner.bytes) return false;
    }
    const auto expired = [](const auto& witnesses) {
        return static_cast<std::size_t>(std::count_if(witnesses.begin(), witnesses.end(),
            [](const auto& weak) { return weak.expired(); }));
    };
    GW_CHECK(retired >= retired_ && owners_.size() == live + retired - retired_);
    GW_CHECK(connections_.size() == owners_.size() && endpoints_.size() == owners_.size());
    GW_CHECK(timers_.size() + (options_.churn ? retired_ / 2 : 0) == s.cancelled);
    if (expired(connections_) != retired - retired_ || expired(endpoints_) != retired - retired_ ||
        expired(timers_) != timers_.size()) return false;

    GW_CHECK(!heldOutput_ && !heldPlan_ && !deferredOffline_);
    for (const auto& [id, owner] : owners_) {
        if (!clients_.contains(id)) GW_CHECK(!sessions_.findByTransport({id}));
    }
    for (const auto& player : players_) {
        if (const auto current = sessions_.findByPlayer(player)) {
            GW_CHECK(clients_.at(current->transportId().value).player == player);
        }
    }
    if (options_.churn && retired && !pruneGuests(retired)) return false;
    if (options_.isolation() && !prunePressure(retired)) return false;
    if (options_.soak && !pruneWave(retired)) return false;
    if (options_.burst && !reclaimBurst(retired)) return false;
    if (options_.continuous && !settleWindow()) return false;
    if (options_.sessions) {
        if (!sessionBroadcastSettled()) return false;
    } else if (options_.tcpClients && !progress_.empty()) {
        // A completed dispatch can precede the last two metric posts to M.
        for (const auto& [id, owner] : owners_) {
            if (scheduled_[id] != 1 || delivered_[id] != 1) return false;
        }
    }
    for (const auto& [id, client] : clients_) {
        const auto current = sessions_.findByTransport({id});
        GW_CHECK(current && current == sessions_.findByPlayer(client.player));
        GW_CHECK(client.phase == Phase::Online && !client.timer.valid());
        GW_CHECK(!client.connection.expired() && current->endpoint() == client.endpoint);
        GW_CHECK(client.binding.tracked() && client.binding.isCurrent());
        GW_CHECK(client.binding.transportId().value == id &&
                 client.binding.sessionId() == current->sessionId() &&
                 client.binding.generation() == current->binding().generation());
        record("resident", client.binding, 0, 0);
    }
    std::printf("online live=%zu retired=%zu commands=%zu broadcasts=%zu cancelled=%zu "
                "pending=0 bytes=0 timers=0\n",
                live, retired, s.submitted, s.completedBroadcasts, s.cancelled);
    return true;
}

// Management consumes the posted broadcast metrics. A complete progress
// snapshot may precede the last metric. Retry before admitting more work.
bool Gateway::settleWindow() {
    management_.assertInLoopThread();
    GW_CHECK(owners_.size() == options_.targets() && owners_.at(1) != owners_.at(2));
    GW_CHECK(players_.size() == options_.targets() && timers_.empty() && seen_.bound == options_.targets() + retired_);
    GW_CHECK(seen_.batches.empty() && seen_.continuations.empty());
    const auto window = seen_.completedBroadcasts + progress_.size();
    if (options_.churn) {
        GW_CHECK(retired_ == 4 * window && logic_->queueSnapshot().droppedStale == window);
        GW_CHECK(seen_.submitted == 8 * window + 40 * expiredGuests_);
    } else if (options_.sustainedOutput()) {
        GW_CHECK(!seed_ && !expiring_ && seen_.submitted == seen_.outputs);
    } else {
        GW_CHECK(seen_.submitted == 5 * window);
    }
    if (window != 0) {
        GW_CHECK(progress_.size() == 1);
        const auto p = progress_.front()->snapshot();
        GW_CHECK(p.complete && p.scheduledEndpoints == options_.targets() && p.acceptedEndpoints == options_.targets());
        GW_CHECK(!p.droppedEndpoints && !p.outstandingTasks && !p.outstandingBytes);
        for (Id id = 1; id <= options_.targets(); ++id) {
            if (scheduled_[id] != window || delivered_[id] != window) return false;
        }
        ++seen_.completedBroadcasts;
        progress_.clear();
    }
    GW_CHECK(sessions_.expireIdle(Clock::now()) == 0);
    const std::hash<std::thread::id> hash;
    std::printf("ol owners m=%zu l=%zu n1=%zu n2=%zu port=%u progress=%zu batches=%zu\n",
                hash(std::this_thread::get_id()), hash(logicThread_), hash(owners_.at(1)), hash(owners_.at(2)),
                static_cast<unsigned>(server_.listenAddress().port()), progress_.size(), seen_.batches.size());
    return true;
}

void Gateway::advance(std::chrono::milliseconds offset, std::size_t expected) {
    management_.assertInLoopThread();
    GW_CHECK(epoch_ + offset > now_);
    now_ = epoch_ + offset;
    GW_CHECK(sessions_.expireIdle(now_) == expected);
    GW_CHECK(sessions_.expireIdle(now_) == 0);
    for (const auto& [id, client] : clients_) {
        const auto current = sessions_.findByPlayer(client.player);
        GW_CHECK(current == sessions_.findByTransport({id}));
        GW_CHECK(static_cast<bool>(current) ==
                 (client.binding.tracked() && client.binding.isCurrent()));
    }
    std::printf("session clock=%lldms expired=%zu online=%zu\n",
                static_cast<long long>(offset.count()), expected, sessions_.size());
}

net::TcpServerStopFuture Gateway::stop(std::size_t expectedOnline, std::size_t commands,
                                       bool pendingOutput) {
    management_.assertInLoopThread();
    const bool logicDrop = options_.stage == Stage::Queued || options_.stage == Stage::Handler;
    const auto drops = options_.sessions ? 2U :
        options_.churn ? seen_.completedBroadcasts : static_cast<std::size_t>(logicDrop);
    GW_CHECK(seen_.submitted == commands && seen_.outputs + drops == commands);
    GW_CHECK(ownerDrops_ == (options_.stage == Stage::Owner || options_.sessions ? 1U : 0U));
    GW_CHECK(heldOutput_.has_value() == options_.rebindUnderPressure() && !heldPlan_);
    GW_CHECK(deferredOffline_.has_value() == options_.rebindUnderPressure());
    if (options_.stage != Stage::None) {
        checkReplacement();
        GW_CHECK(seen_.bound == 3 && seen_.cancelled == 1);
        GW_CHECK(seen_.lateDisconnects == (deferredOffline_ ? 0U : 1U));
    }
    GW_CHECK(sessions_.size() == expectedOnline && clients_.size() == expectedOnline);
    GW_CHECK(server_.connectionCount() == expectedOnline);
    if (commands == 0) GW_CHECK(observe().pendingScopes == 0);
    if (pendingOutput) checkOutputBudgets(true);
    if (heldOutput_) {
        GW_CHECK(pendingOutput && !heldOutput_->binding.isCurrent() && seen_.managementDrops == 0);
        GW_CHECK(heldOutput_->transportId == original_.transportId());
    }
    running_ = false;
    dispatcher_.shutdown();
    auto stopped = server_.stopGracefully({5s});
    std::printf("stop admitted live=%zu outstanding=%zu revokedReply=%d\n",
                expectedOnline, server_.outputMemoryStats().server.pendingBytes, heldOutput_.has_value());
    if (deferredOffline_) {
        retireBinding(original_.transportId().value, *deferredOffline_);
        deferredOffline_.reset();
        GW_CHECK(seen_.lateDisconnects == 1);
        resumeManagement();
    }
    GW_CHECK(seen_.managementDrops == (options_.stage == Stage::Management || options_.sessions ? 1U : 0U));
    GW_CHECK(!heldOutput_ && !deferredOffline_);
    sessions_.shutdown();
    GW_CHECK(sessions_.size() == 0);
    if (pendingOutput) checkOutputBudgets(true);
    return stopped;
}

net::TcpServerStopFuture Gateway::observeStop() {
    return server_.stopGracefully({0ms});
}

void Gateway::retireLogic(std::size_t commands) {
    logicOwner_.assertInLoopThread();
    auto dropped = logic_->stop();
    auto queue = logic_->queueSnapshot();
    GW_CHECK(!queue.accepting && queue.depth == 0 && queue.queuedBytes == 0);
    GW_CHECK(dropped.droppedCommands == 0 && dropped.droppedBytes == 0);
    const bool skipped = options_.stage == Stage::Queued || options_.sessions;
    GW_CHECK(handled_ + skipped == commands && queue.accepted == commands && queue.rejectedStale == 0);
    GW_CHECK(!handlerGate_ && !queueGates_);
    GW_CHECK(queue.droppedStale == revokedHandlers_ + (skipped || options_.stage == Stage::Handler ? 1U : 0U));
    if (options_.burst) {
        GW_CHECK(queue.rejectedFull == 4 && queue.depthHighWatermark == 4 && queue.bytesHighWatermark == 64);
    } else if (options_.isolation()) {
        GW_CHECK(queue.rejectedFull == 2 * (commands / 82) && queue.depthHighWatermark == 4);
        GW_CHECK(queue.bytesHighWatermark == 64);
    } else {
        GW_CHECK(queue.rejectedFull == (options_.pressure == Pressure::LogicQueue ? 1U : 0U));
    }
    GW_CHECK(queue.rejectedPayload == 0 && queue.rejectedStopped == 0);
    std::printf("logic accepted=%zu handled=%zu rejectedStale=%zu droppedStale=%zu\n",
                queue.accepted, handled_, queue.rejectedStale, queue.droppedStale);
    GW_CHECK(logicOwner_.callbackExceptionCount() == 0);
    logic_.reset();
}

void Gateway::checkBudgetEmpty(bool accepting, std::size_t owners) const {
    const auto stats = dispatcher_.outstandingStats();
    GW_CHECK(stats.owners.size() == owners && stats.global.accepting == accepting);
    GW_CHECK(stats.global.tasks == 0 && stats.global.bytes == 0);
    GW_CHECK(stats.global.rejectedGlobalByteReservations == 0);
    for (const auto& owner : stats.owners) {
        GW_CHECK(owner.tasks == 0 && owner.bytes == 0);
        const auto expected = options_.isolation() && owner.ownerId == heldOwner_ ? byteRejects_ : 0U;
        GW_CHECK(owner.rejectedTaskReservations == 0 && owner.rejectedByteReservations == expected);
        if (options_.stage == Stage::Plan || options_.stage == Stage::Dispatch) {
            GW_CHECK(owner.peakTasks == 1 && owner.peakBytes == castBytes);
        }
    }
    std::printf("budget %s owners=%zu tasks=0 bytes=0\n", accepting ? "before-reuse" : "final", owners);
}

void Gateway::verifyReleased(std::size_t peers, std::size_t broadcasts) {
    management_.assertInLoopThread();
    GW_CHECK(management_.callbackExceptionCount() == 0);
    GW_CHECK(clients_.empty() && sessions_.size() == 0 && server_.connectionCount() == 0);
    GW_CHECK(seen_.disconnected == peers && owners_.size() + retired_ == peers);
    GW_CHECK(late_.empty() && guestSessions_.empty());
    if (options_.churn) GW_CHECK(retired_ == 4 * broadcasts && rebounds_ == 2 * broadcasts);
    if (options_.soak) {
        GW_CHECK(retired_ == 34 * highWater_ && rebounds_ == 2 * highWater_);
        GW_CHECK(!seen_.stale && !seen_.queueFull && !seen_.cancelled);
    }
    if (options_.isolation()) {
        GW_CHECK(!seed_ && !expiring_ && 6 * byteRejects_ == broadcasts);
        GW_CHECK(highWater_ == byteRejects_ && retired_ == 16 * byteRejects_ && seen_.queueFull == 2 * byteRejects_);
    }
    const auto admission = server_.admissionStats();
    GW_CHECK(admission.accepted == peers && admission.activeConnections == 0);
    GW_CHECK(admission.authenticated == seen_.bound && admission.authenticationTimedOut == 0);
    if (options_.burst) {
        GW_CHECK(peers == 30 && seen_.bound == peers && retired_ == 28 && rebounds_ == 4 && seen_.queueFull == 4);
        GW_CHECK(!admission.rejectedConnectionLimit && !admission.rejectedPerPeerLimit &&
                 !admission.rejectedPerPeerRateLimit && !admission.rejectedPeerTrackingCapacity);
        GW_CHECK(!waiting_ && reserved_.empty() && !seen_.stale && !seen_.cancelled);
    }
    GW_CHECK(sent_ + seen_.managementDrops + ownerDrops_ + broadcasts == seen_.bound + refreshes_ + seen_.outputs);
    const bool revokeTarget = options_.stage == Stage::Plan || options_.stage == Stage::Dispatch || options_.sessions;
    if (options_.sessions) {
        GW_CHECK(rebounds_ == 2 && refreshes_ == 1 && seen_.lateDisconnects == 2 && seen_.bound == 5);
        GW_CHECK(sessionBroadcastSettled() && broadcasts == 2);
    }
    GW_CHECK(seen_.offlineTargets == (revokeTarget ? 1U : 0U));
    std::set<std::thread::id> workers;
    for (const auto& [id, owner] : owners_) {
        workers.insert(owner);
        GW_CHECK(!sessions_.findByTransport({id}));
        if (options_.sessions) continue;  // Checked per original target in sessionBroadcastSettled.
        const bool old = revokeTarget && id == original_.transportId().value;
        const bool fresh = revokeTarget && id == replacement_.transportId().value;
        const auto expected = old ? 0U : (fresh ? 1U : broadcasts);
        GW_CHECK(delivered_[id] == expected);
        GW_CHECK(scheduled_[id] == expected + (old && options_.stage == Stage::Dispatch));
    }
    GW_CHECK(workersStarted_ == workerExits_.size());
    for (auto& worker : workerExits_) {
        GW_CHECK(worker.get_future().wait_for(0s) == std::future_status::ready);
    }
    GW_CHECK(workers.size() == (options_.instance == 2 ? 1U : peers == 0 ? 0U : 2U));
    if (options_.soak) {
        GW_CHECK(soakFrame_.size() == bulkBytes + 4);
        std::string{}.swap(soakFrame_);
    }
    GW_CHECK(!workers.contains(std::this_thread::get_id()));
    GW_CHECK(!workers.contains(logicThread_) && logicThread_ != std::this_thread::get_id());
    for (const auto& name : players_) GW_CHECK(!sessions_.findByPlayer(name));
    for (const auto& connection : connections_) GW_CHECK(connection.expired());
    for (const auto& endpoint : endpoints_) GW_CHECK(endpoint.expired());
    for (const auto& timer : timers_) GW_CHECK(timer.expired());
    GW_CHECK(timers_.size() + (options_.churn ? retired_ / 2 : 0) == seen_.cancelled);
    GW_CHECK(seen_.completedBroadcasts + progress_.size() == broadcasts);
    if (options_.continuous) GW_CHECK(progress_.empty());
    for (std::size_t i = 0; i < progress_.size(); ++i) {
        const auto result = progress_[i]->snapshot();
        const auto lost = i == 0 && revokeTarget ? 1U : 0U;
        const auto scheduled = i == 0 && options_.stage == Stage::Plan ? 1U : 2U;
        GW_CHECK(result.complete && result.scheduledEndpoints == scheduled);
        GW_CHECK(result.acceptedEndpoints == 2 - lost && result.droppedEndpoints == lost);
        GW_CHECK(result.reasonCount(broadcast::BroadcastReason::OfflineSession) == lost);
        GW_CHECK(result.outstandingTasks == 0 && result.outstandingBytes == 0);
        std::printf("broadcast=%zu scheduled=%u accepted=%zu offline=%u tasks=0 bytes=0\n",
                    i + 1, scheduled, result.acceptedEndpoints, lost);
    }
    checkBudgetEmpty(false, broadcasts == 0 ? 0 : 2);
    const auto memory = server_.outputMemoryStats();
    if (options_.bulkOutput()) checkOutputBudgets(false);
    GW_CHECK(memory.server.pendingBytes == 0);
    GW_CHECK(!memory.global || memory.global->pendingBytes == 0);
    for (const auto& loop : memory.loops) GW_CHECK(loop.pendingBytes == 0);
    std::printf("owners=4 peers=%zu bound=%zu commands=%zu unicasts=%zu broadcasts=%zu "
                "cancelled=%zu stale=%zu Drained remaining=0\n",
                peers, seen_.bound, seen_.submitted, sent_.load(), broadcasts,
                seen_.cancelled, seen_.stale);
}

}  // namespace gateway
