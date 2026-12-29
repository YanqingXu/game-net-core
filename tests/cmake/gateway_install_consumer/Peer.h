// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "Gateway.h"
#include "BulkFrame.h"

#include <gamenet/core/net/SocketsOps.h>

#include <algorithm>
#include <cerrno>
#include <string_view>
#include <utility>

namespace gateway {

static_assert(BulkFrame::block == blockBytes && BulkFrame::size == bulkBytes + 4);

// Independently encode the wire format and compare the entire byte stream,
// including lengths. Only the external coordinator uses blocking sockets.
inline std::string wire(std::string_view payload) {
    GW_CHECK(payload.size() <= bulkBytes);
    const auto length = htonl(static_cast<std::uint32_t>(payload.size()));
    std::string result;
    result.reserve(sizeof(length) + payload.size());
    result.append(reinterpret_cast<const char*>(&length), sizeof(length));
    result.append(payload);
    return result;
}

class Peer {
public:
    // Only the external coordinator constructs peers. This ordinal refers
    // to the actual receiving socket, independently of server telemetry.
    static void beginScenario() { peerCount_ = 0; }

    explicit Peer(const net::InetAddress& address, int receiveBuffer = 0)
        : Peer(Accepted{::socket(address.family(), SOCK_STREAM, IPPROTO_TCP)}, receiveBuffer) {
        GW_CHECK(::connect(socket_, address.getSockAddr(), address.getSockAddrLen()) == 0);
    }

    struct Accepted { net::SocketFd fd; };
    explicit Peer(Accepted socket, int receiveBuffer = 0) : socket_(socket.fd) {
        GW_CHECK(socket_ != net::kInvalidSocket);
#ifdef _WIN32
        const DWORD timeout = 4000;
#else
        const timeval timeout{4, 0};
#endif
        for (const int option : {SO_RCVTIMEO, SO_SNDTIMEO}) {
            GW_CHECK(::setsockopt(socket_, SOL_SOCKET, option,
                     reinterpret_cast<const char*>(&timeout), sizeof(timeout)) == 0);
        }
        if (receiveBuffer > 0) {
            GW_CHECK(::setsockopt(socket_, SOL_SOCKET, SO_RCVBUF,
                     reinterpret_cast<const char*>(&receiveBuffer), sizeof(receiveBuffer)) == 0);
        }
    }

    auto localPort() const { return net::InetAddress(net::sockets::getLocalAddr(socket_)).port(); }
    auto remotePort() const { return net::InetAddress(net::sockets::getPeerAddr(socket_)).port(); }

    Peer(const Peer&) = delete;
    Peer& operator=(const Peer&) = delete;
    ~Peer() { close(); }

    void close() {
        if (socket_ != net::kInvalidSocket) {
            net::sockets::close(std::exchange(socket_, net::kInvalidSocket));
        }
    }

    void write(std::string_view bytes) {
        while (!bytes.empty()) {
            const auto n = net::sockets::write(socket_, bytes.data(), bytes.size());
            if (n < 0 && net::sockets::isInterrupted(net::sockets::lastError())) continue;
            GW_CHECK(n > 0);
            bytes.remove_prefix(static_cast<std::size_t>(n));
        }
    }

    std::string readFrame(std::string_view payload) {
        GW_CHECK(payload.size() <= bulkBytes);
        const auto length = htonl(static_cast<std::uint32_t>(payload.size()));
        std::string received(sizeof(length) + payload.size(), '\0');
        readExact(received.data(), received.size());
        GW_CHECK(std::string_view(received).starts_with(
            std::string_view(reinterpret_cast<const char*>(&length), sizeof(length))));
        GW_CHECK(std::string_view(received).substr(sizeof(length)) == payload);
        return received;
    }

    std::string readBulkFrame() {
        std::string received(BulkFrame::size, '\0');
        readExact(received.data(), received.size());
        GW_CHECK(BulkFrame::complete(received));
        return received;
    }

    void expect(std::string_view payload) {
        const auto received = readFrame(payload);
        if (payload.size() > 128) {
            std::printf("peer received frame bytes=%zu peer=%zu sequence=%zu\n",
                        received.size(), ordinal_, ++sequence_);
        } else {
            std::printf("peer received %.*s peer=%zu sequence=%zu\n",
                        static_cast<int>(payload.size()), payload.data(), ordinal_, ++sequence_);
        }
    }

    // Check every byte without allocating an expected payload, a second
    // encoded copy and a full receive string in the process under test.
    void expectBlocks() {
        std::uint32_t size{};
        readExact(reinterpret_cast<char*>(&size), sizeof(size));
        GW_CHECK(ntohl(size) == bulkBytes);
        std::array<char, blockBytes> bytes;
        for (std::size_t i = 0; i < bulkBytes / blockBytes; ++i) {
            readExact(bytes.data(), bytes.size());
            GW_CHECK(static_cast<unsigned char>(bytes.front()) == i);
            GW_CHECK(std::all_of(bytes.begin()+1, bytes.end(), [](char c) { return c == 'x'; }));
        }
        std::printf("peer received frame bytes=%zu peer=%zu sequence=%zu\n",
                    bulkBytes + sizeof(size), ordinal_, ++sequence_);
    }

    void exchange(std::string_view payload) {
        write(wire(payload));
        expect("REPLY " + std::string(payload));
    }

    // Inspect the server's half-close while retaining our write side.
    void expectEof(bool allowReset = false) {
        char extra{};
        ssize_t n;
        do {
            n = net::sockets::read(socket_, &extra, 1);
        } while (n < 0 && net::sockets::isInterrupted(net::sockets::lastError()));
#ifdef _WIN32
        constexpr int reset = WSAECONNRESET;
#else
        constexpr int reset = ECONNRESET;
#endif
        GW_CHECK(n == 0 || (allowReset && n < 0 && net::sockets::lastError() == reset));
    }

    void finish(bool allowReset = false) {
        expectEof(allowReset);
        close();
    }

    void finishWrite() {
        net::sockets::shutdownWrite(socket_);
        finish();
    }

    void abortiveClose() {
        const linger immediate{1, 0};
        GW_CHECK(::setsockopt(socket_, SOL_SOCKET, SO_LINGER,
                 reinterpret_cast<const char*>(&immediate), sizeof(immediate)) == 0);
        close();
    }

private:
    void readExact(char* data, std::size_t size) {
        std::size_t offset = 0;
        while (offset < size) {
            const auto n = net::sockets::read(socket_, data + offset, size - offset);
            if (n < 0 && net::sockets::isInterrupted(net::sockets::lastError())) continue;
            GW_CHECK(n > 0);
            offset += static_cast<std::size_t>(n);
        }
    }

    inline static std::size_t peerCount_{};
    const std::size_t ordinal_{++peerCount_};
    std::size_t sequence_{};
    net::SocketFd socket_;
};

}  // namespace gateway
