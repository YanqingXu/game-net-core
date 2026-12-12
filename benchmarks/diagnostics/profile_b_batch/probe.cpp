// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0
// Linux loopback diagnostic for four fixed streams without reconnects.
#include <arpa/inet.h>
#include <linux/tcp.h>
#include <sys/socket.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>

extern "C" int __real_accept4(int, sockaddr*, socklen_t*, int);
extern "C" ssize_t __real_send(int, const void*, size_t, int);
extern "C" ssize_t __real_read(int, void*, size_t);

namespace {
void require(bool ok) {
    if (!ok) std::abort();
}

#if TRACE
constexpr unsigned batch = 64 * 260;
constexpr unsigned total = 5000 * 260;
constexpr unsigned batches = (total + batch - 1) / batch;
using Clock = std::chrono::steady_clock;

struct alignas(64) Server {
    std::atomic<int> fd{-1};
    unsigned port{}, bytes{}, calls{}, segments{}, unsent{}, retrans{};
};

struct alignas(64) Client {
    int fd{-1};
    unsigned port{}, sent{}, received{};
    Clock::time_point first;
    std::array<long long, batches> gaps{};
};

unsigned port(int fd, bool peer) {
    sockaddr_in addr{};
    socklen_t length = sizeof addr;
    auto* p = reinterpret_cast<sockaddr*>(&addr);
    require((peer ? ::getpeername(fd, p, &length) : ::getsockname(fd, p, &length)) == 0);
    require(addr.sin_family == AF_INET && ntohl(addr.sin_addr.s_addr) == INADDR_LOOPBACK);
    return ntohs(addr.sin_port);
}

struct Report {
    std::array<Server, 4> servers{};
    std::array<Client, 4> clients{};
    unsigned accepted{};  // Only the accepting thread registers server sockets.
    std::atomic<unsigned> registered{};

    ~Report() {
        // All owners have joined before normal process exit.
        std::fprintf(stderr, "port,client_sent,received,server_sent,sends,segments,unsent,retrans");
        for (unsigned i = 1; i <= batches; ++i) std::fprintf(stderr, ",gap_%u_ns", i);
        std::fputc('\n', stderr);
        for (const auto& c : clients) {
            for (const auto& s : servers) {
                if (s.port != c.port) continue;
                std::fprintf(stderr, "%u,%u,%u,%u,%u,%u,%u,%u", c.port, c.sent, c.received,
                             s.bytes, s.calls, s.segments, s.unsent, s.retrans);
                for (auto gap : c.gaps) std::fprintf(stderr, ",%lld", gap);
                std::fputc('\n', stderr);
            }
        }
    }
} report;
thread_local Client* client{};

void sent(int fd, unsigned n) {
    // The first client write precedes every positive read on its thread.
    if (!client) {
        for (auto& s : report.servers) {
            if (s.fd.load(std::memory_order_acquire) != fd) continue;
            ++s.calls;
            s.bytes += n;
            require(s.bytes <= total);
            if (s.bytes == total) {
                tcp_info info{};
                socklen_t length = sizeof info;
                require(::getsockopt(fd, IPPROTO_TCP, TCP_INFO, &info, &length) == 0);
                require(length >= offsetof(tcp_info, tcpi_data_segs_out) + sizeof info.tcpi_data_segs_out);
                s.segments = info.tcpi_data_segs_out;
                s.unsent = info.tcpi_notsent_bytes;
                s.retrans = info.tcpi_total_retrans;
            }
            return;
        }
        unsigned index = report.registered.fetch_add(1);
        require(index < report.clients.size());
        client = &report.clients[index];
        client->fd = fd;
        client->port = port(fd, false);
    }
    require(client->fd == fd);
    client->sent += n;
    require(client->sent <= total);
}

void received(Client& c, unsigned n) {
    auto now = Clock::now();
    unsigned index = c.received / batch;
    unsigned end = std::min(total, (index + 1) * batch);
    require(index < batches && n <= end - c.received);
    if (c.received % batch == 0) c.first = now;
    c.received += n;
    if (c.received == end) {
        c.gaps[index] = std::chrono::duration_cast<std::chrono::nanoseconds>(now - c.first).count();
    }
}
#endif
} // namespace

extern "C" int __wrap_accept4(int fd, sockaddr* addr, socklen_t* length, int flags) {
    int peer = __real_accept4(fd, addr, length, flags);
    if (peer >= 0) {
        int saved = errno;
        int value = NODELAY;
        socklen_t size = sizeof value;
#if NODELAY
        require(::setsockopt(peer, IPPROTO_TCP, TCP_NODELAY, &value, size) == 0);
#endif
        require(::getsockopt(peer, IPPROTO_TCP, TCP_NODELAY, &value, &size) == 0 && value == NODELAY);
#if TRACE
        require(report.accepted < report.servers.size());
        auto& entry = report.servers[report.accepted++];
        entry.port = port(peer, true);
        entry.fd.store(peer, std::memory_order_release);
#endif
        errno = saved;
    }
    return peer;
}

#if TRACE
extern "C" ssize_t __wrap_send(int fd, const void* data, size_t size, int flags) {
    auto result = __real_send(fd, data, size, flags);
    if (result > 0) {
        int saved = errno;
        sent(fd, static_cast<unsigned>(result));
        errno = saved;
    }
    return result;
}

extern "C" ssize_t __wrap_read(int fd, void* data, size_t size) {
    auto result = __real_read(fd, data, size);
    if (result > 0 && client && client->fd == fd) {
        int saved = errno;
        received(*client, static_cast<unsigned>(result));
        errno = saved;
    }
    return result;
}
#endif
