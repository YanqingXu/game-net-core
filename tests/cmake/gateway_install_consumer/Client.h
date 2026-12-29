// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "Scenario.h"

#include <gamenet/core/net/Buffer.h>
#include <gamenet/core/net/Connector.h>
#include <gamenet/core/net/TcpClient.h>

#include <functional>

namespace gateway {

using net::PostResult;

// C owns the client and one outstanding receipt, including a CAST target.
class Client {
public:
    enum class Use { RoundTrip, Resident, Recovery, Session, Burst, Restart, Endurance };
    static constexpr auto backoff = 500ms;

    Client(net::EventLoop& loop, const net::InetAddress& address, std::string player,
           Use use = Use::RoundTrip)
        : loop_(loop), player_(std::move(player)), use_(use),
          tcp_(&loop, address, player_, {.initRetryDelay = backoff, .maxRetryDelay = backoff,
                .connectTimeout = use == Use::RoundTrip ? 5s : 0s, .enableRetry = use == Use::Recovery}) {
        loop_.assertInLoopThread();
        GW_CHECK(tcp_.retry() == (use == Use::Recovery));
        tcp_.setConnectionBackpressureOptions({.lowWaterMarkBytes = 256, .highWaterMarkBytes = 512,
                                               .hardLimitBytes = 1024, .maxInputBufferBytes = slow() ? bulkBytes + 4 : 1024});
        tcp_.setTerminalConnectFailureCallback([this, address](const auto& target, auto event) {
            loop_.assertInLoopThread();
            GW_CHECK(use_ == Use::Recovery && epoch_ == 2 && phase_ == Phase::Connecting && !tcp_.retry());
            GW_CHECK(!tcp_.connection() && connection_.expired() && target.toIpPort() == address.toIpPort());
            GW_CHECK(event == net::ConnectorEvent::ConnectFailed && ++failures_ == 1);
            phase_ = Phase::Closed;
            std::printf("cr2 terminal epoch=2 reason=ConnectFailed\n");
        });
        tcp_.setCallbackExceptionHandler([](const auto&, const auto&) { GW_CHECK(false && "client callback failed"); });
        tcp_.setConnectionCallback([this](const auto& conn) { changed(conn); });
        tcp_.setMessageCallback([this](const auto& conn, net::Buffer* input) {
            receive(conn, input->retrieveAllAsString());
        });
        tcp_.setCloseInfoCallback([this](const auto& conn, const auto& info) {
            loop_.assertInLoopThread();
            GW_CHECK(phase_ == Phase::Down && conn == connection_.lock() && conn == tcp_.connection());
            GW_CHECK(conn->closeInfo() == info);
            phase_ = Phase::Closed;
            if (superseded_ || rejected_) {
                GW_CHECK(use_ == Use::Session || use_ == Use::Burst);
                GW_CHECK(info.reason == Reason::PeerEof || info.reason == Reason::Reset);
                GW_CHECK((info.reason == Reason::Reset) == (info.nativeError != 0));
                std::printf("%s closed player=%s epoch=%u reason=%s native=%d\n", stage(), player_.c_str(), epoch_,
                            info.reason == Reason::PeerEof ? "PeerEof" : "Reset", info.nativeError);
                return;
            }
            GW_CHECK(info.reason == reason_);
            if (use_ == Use::Restart) {
                GW_CHECK(!info.nativeError);
                const char* reason = reason_ == Reason::PeerEof ? "PeerEof" :
                                     reason_ == Reason::ForcedShutdown ? "ForcedShutdown" : "GracefulShutdown";
                std::printf("cr5 closed player=%s epoch=%u reason=%s\n", player_.c_str(), epoch_, reason);
                return;
            }
            if (use_ == Use::Recovery) {
                const bool reset = reason_ == Reason::Reset;
                GW_CHECK(reset == (info.nativeError != 0));
                std::printf("cr2 closed player=alice epoch=%u reason=%s native=%d\n",
                            epoch_, reset ? "Reset" : "PeerEof", info.nativeError);
                if (epoch_ == 4) {
                    // Still inside the original close callback, before removeConnection.
                    GW_CHECK(tcp_.tryConnect() == PostResult::Accepted && conn == tcp_.connection());
                    GW_CHECK(tcp_.tryStop() == PostResult::Accepted && conn == tcp_.connection());
                    std::printf("cr2 replacement epoch=4 accepted=1 stopped=1\n");
                }
            } else {
                std::printf("%s closed player=%s epoch=%u reason=GracefulShutdown\n", stage(), player_.c_str(), epoch_);
            }
        });
    }

    void start() {
        loop_.assertInLoopThread();
        GW_CHECK(!epoch_ || (use_ == Use::Recovery && released() && (epoch_ == 2 || epoch_ == 3)) ||
                 (use_ == Use::Session && released() && !superseded_ && epoch_ == 1) ||
                 (use_ == Use::Burst && released() && epoch_ < 7) ||
                 (use_ == Use::Restart && released() && epoch_ == 1 && player_ == "alice"));
        if (use_ == Use::Burst) {
            GW_CHECK(!tcp_.retry() && starts_ == epoch_);
            superseded_ = rejected_ = false;
            std::printf("cr4 connect player=%s epoch=%u retry=0\n", player_.c_str(), ++starts_);
        }
        phase_ = Phase::Connecting;
        if (use_ == Use::Recovery || use_ == Use::Resident) {
            std::printf("cr2 connect epoch=%u player=%s retry=%d call=%u\n",
                        epoch_ + 1, player_.c_str(), tcp_.retry(), ++starts_);
        }
        GW_CHECK(tcp_.tryConnect() == PostResult::Accepted);
    }

    net::TcpClientControl control() const { return tcp_.control(); }
    bool resume(unsigned grant);
    bool outstanding() const;
    void awaitServerClose();
    void cancelForQuit();
    void closeForQuit();

    void retry(bool enable) {
        loop_.assertInLoopThread();
        GW_CHECK(use_ == Use::Recovery && quiet(2) && tcp_.retry() != enable);
        GW_CHECK((enable ? tcp_.tryEnableRetry() : tcp_.tryDisableRetry()) == PostResult::Accepted);
        GW_CHECK(tcp_.retry() == enable);
        std::printf("cr2 policy epoch=%u retry=%d\n", epoch_, enable);
    }

    bool armInterruption(unsigned epoch) {
        loop_.assertInLoopThread();
        GW_CHECK(use_ == Use::Recovery && epoch_ == epoch && phase_ == Phase::Online);
        GW_CHECK(received_ == 2 && pending_ && sent_ == 3 && !witness_.expired());
        if (pending_->offset != 2 || tcp_.connection()->pendingOutputBytes()) return false;
        GW_CHECK(framer_->bufferedBytes() == 2 && tcp_.retry() == (epoch != 2));
        reason_ = epoch % 2 ? Reason::PeerEof : Reason::Reset;
        phase_ = Phase::Interrupted;
        std::printf("cr2 partial epoch=%u frame=3 bytes=2\n", epoch);
        return true;
    }

    // Coordinator holds the object alive across this call and a subsequent C barrier.
    void stopFromCoordinator() {
        GW_CHECK(!loop_.isInLoopThread() && tcp_.tryStop() == PostResult::Accepted);
    }

    void checkOffline(unsigned epoch, unsigned failures) const {
        GW_CHECK(released() && epoch_ == epoch && losses_ == epoch && failures_ == failures);
    }

    std::string request(std::string_view verb) const {
        loop_.assertInLoopThread();
        GW_CHECK(phase_ == Phase::Online && !pending_);
        return std::string(verb) + " " + player_ + "/" + std::to_string(epoch_) + "/" + std::to_string(received_);
    }

    void exchange(std::string_view verb) {
        const auto payload = request(verb);
        expect("REPLY " + payload);
        send(payload);
    }

    void expect(const std::string& payload) {
        armReceipt(payload);
    }

    void expectBulk() {
        loop_.assertInLoopThread();
        GW_CHECK(slow() && phase_ == Phase::Online && received_ == 1);
        armReceipt(std::nullopt);
    }

private:
    void armReceipt(std::optional<std::string_view> payload) {
        loop_.assertInLoopThread();
        GW_CHECK((phase_ == Phase::Joining || phase_ == Phase::Online) && !pending_);
        GW_CHECK(received_ < (use_ == Use::Endurance ? 1241U : use_ == Use::Burst ? 11U : use_ == Use::Session ? 8U :
                              use_ == Use::Resident ? 5U : use_ == Use::Recovery ? 3U : 4U));
        GW_CHECK(witness_.expired());
        auto witness = std::make_shared<int>(0);
        witness_ = witness;
        auto timer = loop_.tryRunAfter(5s, [witness, player = player_, epoch = epoch_, frame = received_ + 1] {
            std::fprintf(stderr, "missing client receipt player=%s epoch=%u frame=%u\n",
                         player.c_str(), epoch, frame);
            GW_CHECK(false && "receipt timeout");
        });
        GW_CHECK(timer.result == PostResult::Accepted && timer.timerId.valid());
        pending_.emplace(Expected{payload ? std::optional{wire(*payload)} : std::nullopt, 0, timer.timerId});
    }

public:
    void send(const std::string& payload) {
        GW_CHECK(pending_);
        writeFrame(payload);
    }

    // Session requests that must be revoked upstream still have an
    // application deadline. No wire reply is admissible for these sends.
    void submitOnly(const std::string& payload) {
        loop_.assertInLoopThread();
        GW_CHECK(use_ == Use::Session && phase_ == Phase::Online && !pending_ && !superseded_);
        writeFrame(payload);
    }

    void onDecoded(std::function<void(std::string)> callback) {
        loop_.assertInLoopThread();
        GW_CHECK(use_ == Use::Session && !decoded_ && callback);
        decoded_ = std::move(callback);
    }

    void supersede() {
        loop_.assertInLoopThread();
        GW_CHECK((use_ == Use::Session || (use_ == Use::Burst && player_.starts_with("swap"))) &&
                 quiet(use_ == Use::Burst ? 1 : 2) && !tcp_.retry() && !decoded_);
        GW_CHECK(tcp_.tryStop() == PostResult::Accepted && tcp_.connection()->connected());
        superseded_ = true;
        phase_ = Phase::Closing;
    }

    void overload(unsigned frame) {
        loop_.assertInLoopThread();
        GW_CHECK(use_ == Use::Burst && player_ == "excess" && quiet(frame));
        GW_CHECK(!tcp_.retry() && tcp_.tryStop() == PostResult::Accepted);
        expect("REPLY deny");
        send("deny");
        rejected_ = true;
        phase_ = Phase::Closing;
    }

    unsigned epoch() const {
        loop_.assertInLoopThread();
        return epoch_;
    }

    unsigned login() const {
        loop_.assertInLoopThread();
        GW_CHECK(phase_ == Phase::Online && use_ == Use::Session && !pending_);
        return login_;
    }

    char instance() const {
        loop_.assertInLoopThread();
        return player_.front();
    }

private:
    void writeFrame(const std::string& payload) {
        loop_.assertInLoopThread();
        const auto conn = connection_.lock();
        GW_CHECK(conn && conn == tcp_.connection() && conn->connected());
        const auto frame = framer_->encode(payload);
        GW_CHECK(frame && *frame == wire(payload));
        const auto result = conn->trySend(*frame);
        if (result != net::TcpSendResult::Accepted) {
            if (pending_) retireExpectation();
            GW_CHECK(false && "client send rejected");
        }
        ++sent_;
        std::printf("%s sent player=%s epoch=%u frame=%u bytes=%zu payload=%s\n",
                    stage(), player_.c_str(), epoch_, use_ == Use::Session ? sent_ : received_ + 1,
                    frame->size(), payload.c_str());
    }

public:
    bool quiet(unsigned frame) const {
        loop_.assertInLoopThread();
        if (phase_ != Phase::Online || received_ != frame || pending_) return false;
        const auto conn = connection_.lock();
        GW_CHECK(conn && conn == tcp_.connection() && conn->connected());
        GW_CHECK(framer_ && !framer_->bufferedBytes() && witness_.expired());
        return conn->pendingOutputBytes() == 0;
    }

    void disconnect(unsigned sends, unsigned receipts = 0) {
        GW_CHECK(quiet(use_ == Use::Burst || use_ == Use::Restart || use_ == Use::Endurance ? sends :
                       use_ == Use::Session ? receipts : use_ == Use::Resident ? 5 : 4)
                 && sent_ == sends);
        phase_ = Phase::Closing;
        std::printf("%s closing player=%s epoch=%u\n", stage(), player_.c_str(), epoch_);
        GW_CHECK(tcp_.tryDisconnect() == PostResult::Accepted);
    }

    bool released() const {
        loop_.assertInLoopThread();
        return phase_ == Phase::Closed && !tcp_.connection() && connection_.expired() &&
               !pending_ && witness_.expired() && !framer_ && !decoded_;
    }

private:
    using Reason = net::TcpConnectionCloseReason;
    enum class Phase { Connecting, Joining, Online, Interrupted, Closing, Down, Closed };
    bool slow() const { return use_ == Use::Burst && player_ == "slow"; }
    const char* stage() const {
        if (use_ == Use::Endurance) return "cr6";
        if (use_ == Use::Restart) return "cr5";
        return use_ == Use::Burst ? "cr4" : use_ == Use::RoundTrip ? "cr1" : use_ == Use::Session ? "cr3" : "cr2";
    }
    struct Expected {
        // Only the slow bulk receipt has a pattern instead of owned bytes.
        std::optional<std::string> wireBytes;
        std::size_t offset;
        net::TimerId deadline;
    };

    void changed(const net::TcpConnectionPtr& conn) {
        loop_.assertInLoopThread();
        GW_CHECK(conn->getLoop() == &loop_ && conn == tcp_.connection());
        if (conn->connected()) {
            const bool automatic = use_ == Use::Recovery && epoch_ == 1 && phase_ == Phase::Closed && tcp_.retry();
            GW_CHECK(automatic || phase_ == Phase::Connecting);
            GW_CHECK(connection_.expired() && !framer_ && !pending_ && witness_.expired());
            GW_CHECK(epoch_ < (use_ == Use::Burst ? 7U : use_ == Use::Recovery ? 4U :
                               use_ == Use::Session || use_ == Use::Restart ? 2U : 1U));
            phase_ = Phase::Joining;
            ++epoch_;
            login_ = received_ = sent_ = 0;
            connection_ = conn;
            framer_.emplace(slow() ? bulkBytes : 256);
            std::printf("%s up player=%s epoch=%u port=%u server=%u thread=%zu\n", stage(), player_.c_str(), epoch_,
                        static_cast<unsigned>(conn->localAddress().port()),
                        static_cast<unsigned>(conn->peerAddress().port()),
                        std::hash<std::thread::id>{}(std::this_thread::get_id()));
            const std::string name = use_ == Use::Session && player_ != "bob" ? "alice" :
                                     use_ == Use::Burst && player_.starts_with("swap") ? "swap" : player_;
            expect("JOINED " + name);
            send("JOIN " + name);
            return;
        }
        GW_CHECK(conn->disconnected() && conn == connection_.lock() && !conn->pendingOutputBytes() && framer_);
        std::printf("%s down player=%s epoch=%u\n", stage(), player_.c_str(), epoch_);
        if (use_ == Use::Restart && pending_) {
            GW_CHECK(player_ == "alice" && epoch_ == 1 && phase_ == Phase::Closing && !pending_->offset);
            retireExpectation();
            std::printf("cr5 lost player=alice epoch=1 frame=2 timers=0\n");
        }
        if (rejected_) {
            GW_CHECK(phase_ == Phase::Closing && pending_ && !pending_->offset && !framer_->bufferedBytes());
            retireExpectation();
            std::printf("cr4 rejected player=excess epoch=%u frame=%u timers=0\n", epoch_, sent_);
        }
        if (use_ == Use::Recovery) {
            GW_CHECK(phase_ == Phase::Interrupted && pending_ && pending_->offset == 2 && framer_->bufferedBytes() == 2);
            retireExpectation();
            GW_CHECK(++losses_ == epoch_);
            std::printf("cr2 lost player=alice epoch=%u frame=3 pending=0 timers=0\n", epoch_);
        } else {
            GW_CHECK(phase_ == Phase::Closing && !pending_ && !framer_->bufferedBytes());
        }
        framer_.reset();
        phase_ = Phase::Down;
    }

    void retireExpectation() {
        GW_CHECK(loop_.tryCancel(pending_->deadline) == PostResult::Accepted);
        pending_.reset();
        GW_CHECK(witness_.expired());
    }

    void receive(const net::TcpConnectionPtr& conn, std::string_view bytes) {
        loop_.assertInLoopThread();
        GW_CHECK(conn == connection_.lock() && conn == tcp_.connection() && !bytes.empty());
        GW_CHECK(phase_ == Phase::Joining || phase_ == Phase::Online);
        GW_CHECK(pending_ && framer_);
        auto& next = *pending_;
        // Compare the actual length prefix and body independently of PacketFramer.
        const auto size = next.wireBytes ? next.wireBytes->size() : BulkFrame::size;
        if (next.wireBytes) {
            GW_CHECK(std::string_view(*next.wireBytes).substr(next.offset).starts_with(bytes));
        } else {
            GW_CHECK(slow() && BulkFrame::matches(next.offset, bytes));
        }
        next.offset += bytes.size();
        const auto result = framer_->push(bytes);
        GW_CHECK(!result.needsContinuation);
        if (next.offset < size) {
            GW_CHECK(result.frames.empty() && result.status == gamenet::protocol::FrameStatus::NeedMoreData);
            return;
        }
        GW_CHECK(result.status == gamenet::protocol::FrameStatus::FramesReady && result.frames.size() == 1);
        GW_CHECK(next.offset == size && !framer_->bufferedBytes());
        GW_CHECK(next.wireBytes ? result.frames.front() == std::string_view(*next.wireBytes).substr(4)
                                : BulkFrame::decoded(result.frames.front()));
        retireExpectation();
        phase_ = Phase::Online;
        if (use_ == Use::Session && result.frames.front().starts_with("JOINED ")) ++login_;
        ++received_;
        std::printf("%s received player=%s epoch=%u frame=%u bytes=%zu payload=%s\n",
                    stage(), player_.c_str(), epoch_, received_, size,
                    size == bulkBytes + 4 ? "bulk" : result.frames.front().c_str());
        if (decoded_) std::exchange(decoded_, {})(result.frames.front());
    }

    net::EventLoop& loop_;
    const std::string player_;
    const Use use_;
    Reason reason_{Reason::GracefulShutdown};
    Phase phase_{Phase::Connecting};
    unsigned starts_{}, failures_{}, losses_{};
    unsigned epoch_{}, login_{}, sent_{}, received_{};
    std::weak_ptr<net::TcpConnection> connection_;
    std::optional<gamenet::protocol::PacketFramer> framer_;
    std::optional<Expected> pending_;
    std::weak_ptr<int> witness_;
    std::function<void(std::string)> decoded_;
    bool superseded_{}, rejected_{};
    net::TcpClient tcp_;
};

}  // namespace gateway
