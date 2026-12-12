// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0
#include "OnDemandBatch.h"

#include <arpa/inet.h>
#include <linux/tcp.h>
#include <sys/socket.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>

extern "C" int __real_accept4(int, sockaddr*, socklen_t*, int);
extern "C" ssize_t __real_send(int, const void*, size_t, int);

namespace {
void check(bool ok) {
    if (!ok) std::abort();
}
struct alignas(64) Socket {
    std::atomic<int> fd{-1};
    int port{}, sndbuf{};
    unsigned bytes{}, sends{}, partial{}, blocked{}, segments{}, retrans{};
};

bool checkedAtStop{};
struct Record {
    unsigned accepted{};
    std::array<Socket, 4> peers{};
    ~Record() {
        auto& b = study::sharedBudget;
        auto& c = study::cacheStats;
        std::fprintf(stderr,
            "{\"limit\":%u,\"live\":%u,\"peak\":%u,\"acquired\":%u,\"released\":%u,"
            "\"denied\":%u,\"failed\":%u,\"slots\":%u,\"workers\":%u,\"hits\":%u,"
            "\"returns\":%u,\"retired\":%u,\"positions\":%u,\"stop_checked\":%u,\"sockets\":[",
            b.limit, b.live.load(), b.peak.load(), b.acquired.load(),
            b.released.load(), b.denied.load(), b.failed.load(), unsigned(STUDY_CACHE_SLOTS),
            c.workers.load(), c.hits.load(), c.returns.load(), c.retired.load(),
            c.positions.load(), unsigned(checkedAtStop));
        for (unsigned i = 0; i < accepted; ++i) {
            auto& s = peers[i];
            std::fprintf(stderr,
                "%s{\"port\":%d,\"sndbuf\":%d,\"bytes\":%u,\"sends\":%u,"
                "\"partial\":%u,\"blocked\":%u,\"segments\":%u,\"retrans\":%u}",
                i ? "," : "", s.port, s.sndbuf, s.bytes, s.sends,
                s.partial, s.blocked, s.segments, s.retrans);
        }
        std::fprintf(stderr, "]}\n");
    }
} record;
}

// The client object is shared across arms. Keep all policy-dependent
// definitions in translation units built with identical slot settings.
extern "C" void check_storage_at_stop() {
    auto& b = study::sharedBudget;
    auto& c = study::cacheStats;
    check(!b.live && !c.positions && b.acquired == b.released);
    if (STUDY_CACHE_SLOTS) {
        check(c.workers == 2 && c.retired <= 2 * STUDY_CACHE_SLOTS);
        check(c.returns == b.acquired + c.hits);
    }
    checkedAtStop = true;
}

extern "C" int __wrap_accept4(int fd, sockaddr* addr, socklen_t* length, int flags) {
    const int peer = __real_accept4(fd, addr, length, flags);
    if (peer < 0) return peer;
    int saved = errno;
    check(record.accepted < record.peers.size());
    auto& s = record.peers[record.accepted++];
    sockaddr_in a{};
    socklen_t n = sizeof a;
    check(::getpeername(peer, reinterpret_cast<sockaddr*>(&a), &n) == 0 &&
          a.sin_family == AF_INET && ntohl(a.sin_addr.s_addr) == INADDR_LOOPBACK);
    s.port = ntohs(a.sin_port);
    int value = 1;
    n = sizeof value;
    check(::setsockopt(peer, IPPROTO_TCP, TCP_NODELAY, &value, n) == 0);
    check(::getsockopt(peer, IPPROTO_TCP, TCP_NODELAY, &value, &n) == 0 && value == 1);
    value = 32768;
    check(::setsockopt(peer, SOL_SOCKET, SO_SNDBUF, &value, n) == 0);
    check(::getsockopt(peer, SOL_SOCKET, SO_SNDBUF, &s.sndbuf, &n) == 0);
    s.fd.store(peer, std::memory_order_release);
    errno = saved;
    return peer;
}

extern "C" ssize_t __wrap_send(int fd, const void* bytes, size_t len, int flags) {
    const auto sent = __real_send(fd, bytes, len, flags);
    const int saved = errno;
    for (auto& peer : record.peers) {
        if (peer.fd.load(std::memory_order_acquire) != fd) continue;
        if (sent < 0 && (saved == EAGAIN || saved == EWOULDBLOCK)) ++peer.blocked;
        if (sent > 0) {
            ++peer.sends;
            peer.partial += static_cast<size_t>(sent) < len;
            peer.bytes += static_cast<unsigned>(sent);
            if (peer.bytes == 4096 * 260) {
                tcp_info tcp{};
                socklen_t n = sizeof tcp;
                check(::getsockopt(fd, IPPROTO_TCP, TCP_INFO, &tcp, &n) == 0 &&
                      n >= offsetof(tcp_info, tcpi_data_segs_out) + sizeof tcp.tcpi_data_segs_out);
                peer.segments = tcp.tcpi_data_segs_out;
                peer.retrans = tcp.tcpi_total_retrans;
            }
        }
        break;
    }
    errno = saved;
    return sent;
}
