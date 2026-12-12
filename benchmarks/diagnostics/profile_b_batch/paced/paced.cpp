// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0
// Linux-only Profile B diagnostic. No client waits for an echo before its next write.
#include "runtime_profiles/MultiIoQueuedEvent.h"
#include "gamenet/core/net/EventLoop.h"
#include "gamenet/core/net/EventLoopThread.h"
#include "gamenet/core/net/SocketsOps.h"
#include "gamenet/protocol/PacketFramer.h"

#ifdef STUDY_PINNED
#include "Affinity.h"
#endif

#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

extern "C" void check_storage_at_stop();

using namespace std::chrono_literals;

namespace {
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
namespace sockets = gamenet::net::sockets;
constexpr std::size_t clients = 4, messages = 4096, payload = 256, batch = 32;
constexpr std::size_t frame = payload + gamenet::protocol::PacketFramer::kLengthBytes;
constexpr auto period = 2ms, hold = 160ms;

void require(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

std::int64_t us(Clock::duration d) {
    return std::chrono::duration_cast<std::chrono::microseconds>(d).count();
}

using Samples = std::vector<std::int64_t>;

std::int64_t p99(Samples& values) {
    std::sort(values.begin(), values.end());
    return values.at((values.size() * 99 + 99) / 100 - 1);
}

struct Result {
    Samples latency;
    Samples lag;
    std::size_t outstandingMax{};
    int receiveBuffer{};
    unsigned port{};
    Time finished{};
};

struct ClientSocket {
    gamenet::net::SocketFd fd;
    ~ClientSocket() { sockets::close(fd); }
};

void exercise(const gamenet::net::InetAddress& address, std::size_t id, bool slow,
              const gamenet::protocol::PacketFramerOptions& framing,
              std::shared_future<Time> gate, Result& r) {
    gamenet::protocol::PacketFramer framer(framing);
    std::string wire;
    wire.reserve(frame * messages);
    for (std::size_t i = 0; i < messages; ++i) {
        auto body = std::to_string(id) + "/" + std::to_string(i);
        body.resize(payload, '.');
        wire += framer.encode(body).value();
    }
    require(wire.size() == frame * messages, "encoded workload");
    r.latency.reserve(messages);
    r.lag.reserve(messages / batch);
    const ClientSocket sock{sockets::createNonblockingOrDie(address.family())};
    const auto fd = sock.fd;
    if (slow) {
        const int bytes = 8192;
        socklen_t len = sizeof r.receiveBuffer;
        require(::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &bytes, sizeof bytes) == 0 &&
                ::getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &r.receiveBuffer, &len) == 0 &&
                r.receiveBuffer > 0 && r.receiveBuffer <= 32768, "receive window");
    }
#ifdef STUDY_PINNED
    // Serialize setup only. The timer opens the next connection once its
    // predecessor has an owner. All four clients retain one common schedule.
    const auto until = Clock::now() + 4s;
    while (placement::opened.load() < id) {
        require(Clock::now() < until, "connection order timeout");
        std::this_thread::sleep_for(100us);
    }
#endif
    if (sockets::connect(fd, address.getSockAddr(), address.getSockAddrLen()) < 0) {
        const int error = sockets::lastError();
        require(sockets::isInProgress(error) || sockets::isWouldBlock(error), "connect");
    }
    require(gate.wait_for(5s) == std::future_status::ready, "start timeout");
    const Time start = gate.get();
#ifndef STUDY_PINNED
    if (slow)
#endif
    {
        sockaddr_in addr{};
        socklen_t len = sizeof addr;
        require(::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) == 0 &&
                addr.sin_family == AF_INET && addr.sin_port != 0, "client port");
        r.port = ntohs(addr.sin_port);
#ifdef STUDY_PINNED
        placement::clientPorts[id] = r.port;
#endif
    }
    const Time resume = start + (slow ? hold : 0ms);
    const Time deadline = start + 12s;
    const auto due = [&](std::size_t index) {
        return start + period * static_cast<int>(index / batch);
    };

    std::array<char, 65536> input;
    std::size_t sent = 0;
    while (r.latency.size() < messages) {
        const auto now = Clock::now();
        require(now < deadline, "I/O timeout");
        auto wake = deadline;
        pollfd watch{fd, 0, 0};
        if (now < resume) wake = resume;
        else watch.events |= POLLIN;
        const auto scheduled = due(sent / frame);
        if (sent < wire.size()) {
            if (now < scheduled) wake = std::min(wake, scheduled);
            else watch.events |= POLLOUT;
        }
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(wake - now).count();
        const timespec timeout{ns / 1000000000, ns % 1000000000};
        const int rc = ::ppoll(&watch, 1, &timeout, nullptr);
        if (rc < 0 && errno == EINTR) continue;
        require(rc >= 0 && !(watch.revents & (POLLERR | POLLHUP | POLLNVAL)), "poll");
        if (watch.revents & POLLOUT) {
            // A delayed producer catches up against the original schedule.
            const auto left = frame * batch - sent % (frame * batch);
            const auto n = sockets::write(fd, wire.data() + sent, left);
            if (n > 0) {
                sent += static_cast<std::size_t>(n);
                if (sent % (frame * batch) == 0) r.lag.push_back(us(Clock::now() - scheduled));
                r.outstandingMax = std::max(r.outstandingMax, sent / frame - r.latency.size());
            } else {
                const int e = sockets::lastError();
                require(n < 0 && (sockets::isWouldBlock(e) || sockets::isInterrupted(e)), "write");
            }
        }
        if (!(watch.revents & POLLIN)) continue;
        const auto n = sockets::read(fd, input.data(), input.size());
        const auto arrived = Clock::now();
        if (n <= 0) {
            const int e = sockets::lastError();
            require(n < 0 && (sockets::isWouldBlock(e) || sockets::isInterrupted(e)), "read");
            continue;
        }
        auto decoded = framer.push(std::string_view(input.data(), static_cast<std::size_t>(n)));
        for (;;) {
            require(!framer.faulted(), "decoder");
            for (const auto& reply : decoded.frames) {
                const auto i = r.latency.size();
                require(i < sent / frame &&
                        reply == std::string_view(wire).substr((i + 1) * frame - payload, payload),
                        "wrong payload, connection or order");
                r.latency.push_back(us(arrived - due(i)));
            }
            if (!decoded.needsContinuation) break;
            decoded = framer.push({});
        }
        r.finished = arrived;
    }
    require(sent == wire.size() && r.lag.size() == messages / batch &&
            !framer.bufferedBytes() && (!slow || r.outstandingMax > batch), "client accounting");
}

int run(bool slow) {
    gamenet::examples::MultiIoQueuedEventOptions options;
    options.ioThreads = 2;
    options.framing.maxPayloadBytes = 65536;
    options.framing.maxBufferedBytes = 2 * 1024 * 1024;
    options.framing.maxFramesPerPush = 256;
    options.framing.maxFrameBytesPerPush = 4 * 1024 * 1024;
    options.queueLimits = {.maxCommands = 65536, .maxQueuedBytes = 64 * 1024 * 1024,
                           .maxPayloadBytes = 65536};
    options.maxCommandsPerDrain = 256;
    options.admission.maxConnections = clients;
    options.maxHandlerWallTime = 100ms;

#ifdef STUDY_PINNED
    placement::setup();
    gamenet::net::EventLoopThread logic([](auto*) { placement::pin(1); });
#else
    gamenet::net::EventLoopThread logic;
#endif
    auto* logicLoop = logic.startLoop();
    gamenet::net::EventLoop base;
    auto profile = std::make_unique<gamenet::examples::MultiIoQueuedEvent>(
        &base, logicLoop, gamenet::net::InetAddress(0, true),
        [](auto, std::string_view text) {
            return gamenet::examples::MultiIoQueuedHandlerResult{.reply = std::string(text)};
        }, options);
    profile->start();

    std::array<Result, clients> results;
    std::promise<Time> startPromise;
    auto gate = startPromise.get_future().share();
    const auto address = profile->listenAddress();
    std::atomic<std::size_t> done{};
    std::atomic<bool> failed{};
    std::vector<std::jthread> workers;
    for (std::size_t i = 0; i < clients; ++i) {
        workers.emplace_back([&, i] {
            try {
#ifdef STUDY_PINNED
                placement::pin(4 + i);
#endif
                exercise(address, i, slow && i == 0, options.framing, gate, results[i]);
            } catch (const std::exception& error) {
                std::cerr << "client " << i << " failed " << error.what() << '\n';
                failed.store(true);
            }
            done.fetch_add(1);
        });
    }
    Time start{}, stopping{}, stopped{};
    gamenet::examples::MultiIoQueuedStopHandle stop;
    static_cast<void>(base.runEvery(1ms, [&] {
        if (start == Time{}) {
            const auto snapshot = profile->metrics();
#ifdef STUDY_PINNED
            placement::opened.store(static_cast<unsigned>(snapshot.connectionsOpened));
#endif
            if (snapshot.connectionsOpened == clients && snapshot.networkOwnerCount == 2) {
                start = Clock::now() + 10ms;
                startPromise.set_value(start);
            }
        }
        if (done.load() != clients) return;
        if (!stop.valid()) {
            stopping = Clock::now();
            stop = profile->stopGracefully({.drainTimeout = 0ms});
        }
        if (stop.networkStop.wait_for(0s) == std::future_status::ready &&
            stop.logicStop.wait_for(0s) == std::future_status::ready) {
            stopped = Clock::now();
            check_storage_at_stop();
            base.quit();
        }
    }));
    base.loop();
    workers.clear();
    const auto m = profile->metrics();
    profile.reset();
    logic.stop();
    constexpr auto count = clients * messages;
    require(!failed.load() && stopped >= stopping && stopping > start &&
            m.connectionsOpened == clients && m.connectionsClosed == clients &&
            m.networkOwnerCount == 2 && m.networkOwnerViolations == 0 &&
            m.logicOwnerViolations == 0 && m.endpointOwnerViolations == 0 &&
            m.commandsAccepted == count && m.handlerCalls == count &&
            m.outputPosts == count && m.outputsAccepted == count &&
            m.producerWakePosts + m.producerWakeMerges == count &&
            m.crossDomainHandoffs == 2 * count && m.queue.depth == 0 &&
            m.queue.queuedBytes == 0 && m.queue.droppedOnStop == 0 &&
            m.logicStopDroppedCommands == 0 && m.queueFullRejections == 0 &&
            m.outputOverloads == 0 && m.staleInputs == 0 && m.staleOutputs == 0 &&
            m.profileTerminalFailures == 0, "owner, queue or stop invariant");

    Samples fast, lag;
    Time last{};
    for (std::size_t i = 0; i < clients; ++i) {
        auto& r = results[i];
        if (i != 0) fast.insert(fast.end(), r.latency.begin(), r.latency.end());
        lag.insert(lag.end(), r.lag.begin(), r.lag.end());
        last = std::max(last, r.finished);
    }
    auto& held = results[0];
    std::cout << "{\"schema\":\"gamenet.profile_b_paced.v1\",\"status\":\"ok\""
              << ",\"scenario\":\"" << (slow ? "slow" : "paced") << "\""
              << ",\"clients\":" << clients << ",\"io_threads\":" << options.ioThreads
              << ",\"messages_per_client\":" << messages << ",\"payload_bytes\":" << payload
              << ",\"batch_messages\":" << batch << ",\"period_us\":" << us(period)
              << ",\"target_messages_per_second\":" << clients * batch * 1000000 / us(period)
              << ",\"hold_us\":" << (slow ? us(hold) : 0)
              << ",\"replies\":" << count << ",\"cross_domain_handoffs\":" << m.crossDomainHandoffs
              << ",\"network_to_logic_p99_us\":" << m.networkToLogicP99Us
              << ",\"logic_to_network_p99_us\":" << m.logicToNetworkP99Us
              << ",\"queue_oldest_age_max_us\":" << m.queueOldestAgeMaxUs
              << ",\"queue_depth_high_watermark\":" << m.queue.depthHighWatermark
              << ",\"queue_depth_at_stop\":" << m.queue.depth
              << ",\"fast_p99_us\":" << p99(fast)
              << ",\"slow_p99_us\":" << (slow ? std::to_string(p99(held.latency)) : "null")
              << ",\"send_lag_p99_us\":" << p99(lag) << ",\"send_lag_max_us\":" << lag.back()
              << ",\"slow_max_outstanding\":" << (slow ? std::to_string(held.outstandingMax) : "null")
              << ",\"slow_rcvbuf_bytes\":" << (slow ? std::to_string(held.receiveBuffer) : "null")
              << ",\"slow_port\":" << (slow ? std::to_string(held.port) : "null")
              << ",\"elapsed_us\":" << us(last - start) << ",\"shutdown_us\":" << us(stopped - stopping);
#ifdef STUDY_PINNED
    placement::report(std::cout);
#endif
    std::cout << "}\n" << std::flush;
    return std::cout ? 0 : 2;
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string_view scenario(argv[1]);
    if (scenario != "paced" && scenario != "slow") return 2;
    ::alarm(25); // Fail closed even if an owner or stop future never makes progress.
    try {
        return run(scenario == "slow");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
