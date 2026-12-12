// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

// GNU ld --wrap measures external calls by the linked objects. No timings
// or claims about inlined calls, shared libraries or kernel copies.
#include "gamenet/core/net/EventLoop.h"
#include "gamenet/experimental/io_uring/IoUringTcpConnectionHub.h"

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <thread>

namespace u = gamenet::experimental::io_uring;
using std::size_t;

#define CHECK(expression)                         \
    do {                                          \
        if (!(expression)) {                      \
            std::fprintf(stderr, "%d: %s\n",      \
                         __LINE__, #expression);  \
            std::abort();                         \
        }                                         \
    } while (false)

struct Counts {
    size_t allocations{}, allocated{}, copied{}, moved{}, filled{};
};
static thread_local Counts* active = nullptr;

extern "C" {
void* __real__Znwm(size_t);
void* __real_memcpy(void*, const void*, size_t);
void* __real_memmove(void*, const void*, size_t);
void* __real_memset(void*, int, size_t);
void* __wrap__Znwm(size_t n) {
    auto* p = __real__Znwm(n);
    if (active) {
        ++active->allocations;
        active->allocated += n;
    }
    return p;
}
void* __wrap_memcpy(void* dst, const void* src, size_t n) {
    if (active) active->copied += n;
    return __real_memcpy(dst, src, n);
}
void* __wrap_memmove(void* dst, const void* src, size_t n) {
    if (active) active->moved += n;
    return __real_memmove(dst, src, n);
}
void* __wrap_memset(void* dst, int c, size_t n) {
    if (active) active->filled += n;
    return __real_memset(dst, c, n);
}
}

namespace {

void printCounts(size_t frame, size_t count, size_t cap, size_t completions,
                 const char* phase, const Counts& m) {
    std::printf("%zu,%zu,%zu,%zu,%s,%zu,%zu,%zu,%zu,%zu\n", frame, count, cap,
        completions, phase, m.allocations, m.allocated, m.copied, m.moved, m.filled);
}

void rejectedSend() {
    gamenet::net::EventLoop loop;
    u::IoUringCompletionEngine engine(&loop, {
        .maxBytesPerOperation = 4096, .maxOwnedBytes = 4096,
    });
    int pair[2]{};
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) == 0);
    const std::string payload(4096, 'x');
    CHECK(engine.enqueueSend(pair[0], payload).result ==
        u::IoUringSubmissionResult::Accepted);
    Counts counts;
    active = &counts;
    const auto rejected = engine.enqueueSend(pair[0], payload);
    active = nullptr;
    CHECK(rejected.result == u::IoUringSubmissionResult::ByteLimit);
    CHECK(engine.metrics().ownedBytes == payload.size());
    CHECK(engine.shutdown(std::chrono::seconds(2)) == u::IoUringShutdownResult::Drained);
    CHECK(engine.takeNextNotice().has_value());
    CHECK(engine.metrics().ownedBytes == 0);
    ::close(pair[0]);
    ::close(pair[1]);
    printCounts(payload.size(), 1, payload.size(), 0, "rejected", counts);
}

void trial(size_t frame, size_t count, size_t cap) {
    ::alarm(10);
    const int listener = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    auto* sa = reinterpret_cast<sockaddr*>(&addr);
    socklen_t len = sizeof(addr);
    CHECK(::bind(listener, sa, len) == 0 && ::listen(listener, 1) == 0);
    CHECK(::getsockname(listener, sa, &len) == 0);
    const int peer = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_TCP);
    CHECK(::connect(peer, sa, len) == 0);
    const int local = ::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
    CHECK(local >= 0);
    ::close(listener);

    const size_t bytes = frame * count;
    std::string expected(bytes, '\0');
    for (size_t i = 0; i < bytes; ++i) {
        expected[i] = static_cast<char>((i * 31 + i / frame) % 251);
    }
    std::string source = expected;
    std::thread reader([&] {
        std::string actual(bytes + 1, '\0');
        size_t offset = 0;
        for (;;) {
            auto n = ::recv(peer, actual.data() + offset, actual.size() - offset, 0);
            if (n < 0 && errno == EINTR) continue;
            CHECK(n >= 0);
            if (!n) break;
            offset += static_cast<size_t>(n);
            CHECK(offset <= bytes);
        }
        CHECK(offset == bytes && actual.compare(0, bytes, expected) == 0);
        CHECK(::shutdown(peer, SHUT_WR) == 0);
        ::close(peer);
    });

    Counts first{}, queued{}, dispatch{};
    size_t pending = bytes, completions = 0;
    gamenet::net::EventLoop loop;
    u::IoUringTcpConnectionHubOptions options;
    options.maxConnections = 2;
    options.maxSendBytesPerOperation = cap;
    u::IoUringTcpConnectionHub hub(&loop, options, [&](const auto&) { loop.quit(); });
    auto route = hub.addConnection(local, [](auto, auto) { CHECK(false); },
        [&](auto, auto) { CHECK(hub.stop()); },
        [&](auto, size_t left) {
            CHECK(left < pending && pending - left <= cap);
            pending = left;
            ++completions;
            if (!left) active = nullptr;
        });
    CHECK(route.result == u::IoUringTcpHubAddResult::Accepted);
    for (size_t i = 0; i < count; ++i) {
        std::string_view payload(source.data() + i * frame, frame);
        active = i == 0 ? &first : &queued;
        auto result = hub.send(route.identity, payload);
        active = nullptr;
        CHECK(result == u::IoUringTcpHubSendResult::Accepted);
    }
    std::fill(source.begin(), source.end(), '!');
    CHECK(hub.shutdownConnection(route.identity));
    active = &dispatch; // Includes event-loop overhead up to final output progress.
    loop.loop();
    active = nullptr;
    reader.join();
    const auto stopped = hub.stopFuture().get();
    const auto& h = stopped.hub;
    const auto& e = stopped.pump.engine;
    const auto& c = route.stopFuture.get().connection;
    CHECK(pending == 0 && c.sendAdmissions == count && c.sendTerminals == completions);
    CHECK(c.sendSubmissions == completions && c.maxActiveSends == 1);
    CHECK(c.bytesSent == bytes && c.bytesDiscarded == 0 && c.writeHalfCloses == 1);
    CHECK(c.pendingSendSegments == 0 && c.pendingSendBytes == 0);
    CHECK(stopped.allConnectionsStopped);
    CHECK(stopped.pump.result == u::IoUringEventLoopPumpStopResult::Drained);
    CHECK(h.connectionsRetired == 1 && h.socketCloseCount == 1 && h.activeConnections == 0);
    CHECK(!h.activeOperationRoutes && !h.pendingSendBytes && !h.engineRejections);
    CHECK(!h.callbackFailures && !h.invariantFailures && !e.staleCqes);
    CHECK(!e.activeOperations && !e.pendingSubmissions && !e.pendingCancelCompletions);
    CHECK(!e.readyNotices && !e.ownedBytes && e.operationsAccepted == e.terminalNotices);
    ::alarm(0);
    const auto print = [&](const char* phase, const Counts& counts) {
        printCounts(frame, count, cap, completions, phase, counts);
    };
    print("first", first);
    if (count > 1) print("queued", queued);
    print("dispatch", dispatch);
}

}  // namespace

int main() {
    std::puts("frame_bytes,frames,cap,send_cqes,phase,new_calls,new_bytes,memcpy_bytes,memmove_bytes,memset_bytes");
    rejectedSend();
    for (size_t bytes : {64, 4096}) {
        trial(bytes, 1, bytes);
        trial(bytes, 8, bytes);
    }
    trial(32768, 1, 4096);
}
