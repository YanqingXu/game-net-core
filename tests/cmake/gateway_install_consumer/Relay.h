// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "Peer.h"

#include <gamenet/core/net/Socket.h>

#ifndef _WIN32
#include <sys/select.h>
#endif

namespace gateway {

// A single loopback hop, driven only by the coordinator. The listener can
// disappear independently of the gateway and the already accepted stream.
class Relay {
public:
    Relay() {
        bind();
        address_ = net::InetAddress(net::sockets::getLocalAddr(listener_->fd()));
        GW_CHECK(address_.port() && listener_->tryListen());
    }

    const net::InetAddress& address() const { return address_; }

    void suspend(unsigned epoch) {
        listener_.reset();
        bind();
        std::printf("cr2 unlistened epoch=%u port=%u\n", epoch, address_.port());
    }

    void restore(unsigned epoch) {
        GW_CHECK(listener_->tryListen());
        std::printf("cr2 listen epoch=%u port=%u\n", epoch, address_.port());
    }

    void requireSilent(unsigned epoch) {
        GW_CHECK(!readable(1));
        std::printf("cr2 silent epoch=%u ms=1000 accepted=0\n", epoch);
    }

    void connect(const net::InetAddress& gateway, int receiveBuffer = 0) {
        GW_CHECK(!front_ && !upstream_ && readable(6));
        front_.emplace(Peer::Accepted{::accept(listener_->fd(), nullptr, nullptr)});
        upstream_.emplace(gateway, receiveBuffer);
        GW_CHECK(front_->localPort() == address_.port() && upstream_->remotePort() == gateway.port());
    }

    // CR4 pauses only the coordinator's upstream read. Neither loopback
    // stream is replaced, and both requests and replies use the actual bytes.
    void slowRequest(unsigned epoch, std::string_view request) {
        if (request == "JOIN slow") {
            std::printf("cr4 relay epoch=%u port=%u downstream=%u upstream=%u window=16384\n",
                        epoch, address_.port(), front_->remotePort(), upstream_->localPort());
        }
        upstream_->write(front_->readFrame(request));
    }

    void slowReply(unsigned epoch, unsigned frame, std::string_view reply) {
        auto bytes = upstream_->readFrame(reply);
        std::printf("cr4 forwarded epoch=%u frame=%u bytes=%zu\n", epoch, frame, bytes.size());
        front_->write(bytes);
    }

    void slowBulk(unsigned epoch) {
        const auto bytes = upstream_->readBulkFrame();
        std::printf("cr4 forwarded epoch=%u frame=2 bytes=%zu\n", epoch, bytes.size());
        front_->write(bytes);
    }

    void finishSlow() {
        front_->finish();
        front_.reset();
        retireUpstream();
    }

    void forward(unsigned epoch, unsigned frame) {
        const auto request = frame == 1 ? "JOIN alice" :
            "ECHO alice/" + std::to_string(epoch) + "/" + std::to_string(frame - 1);
        const auto inbound = front_->readFrame(request);
        upstream_->write(inbound);
        const auto reply = upstream_->readFrame(frame == 1 ? "JOINED alice" : "REPLY " + request);
        const auto bytes = frame == 3 ? 2U : reply.size();
        std::printf("cr2 relay epoch=%u frame=%u downstream=%u upstream=%u request=%zu reply=%zu forwarded=%zu\n",
                    epoch, frame, front_->remotePort(), upstream_->localPort(), inbound.size(), reply.size(), bytes);
        front_->write(std::string_view(reply).substr(0, bytes));
    }

    void retireUpstream() {
        upstream_->finishWrite();
        upstream_.reset();
    }

    void interrupt(unsigned epoch) {
        GW_CHECK(!upstream_);
        if (epoch % 2) front_->finishWrite();
        else front_->abortiveClose();
        front_.reset();
    }

private:
    void bind() {
        listener_ = std::make_unique<net::Socket>(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
        GW_CHECK(net::sockets::isValid(listener_->fd()));
        listener_->setReuseAddr(true);
        GW_CHECK(listener_->tryBindAddress(address_));
    }

    bool readable(int seconds) const {
        const auto fd = listener_->fd();
        fd_set ready;
        FD_ZERO(&ready);
#ifdef _WIN32
        constexpr int nfds = 0;
#else
        GW_CHECK(fd >= 0 && fd < FD_SETSIZE);
        const int nfds = fd + 1;
#endif
        FD_SET(fd, &ready);
        timeval timeout{seconds, 0};
        const auto count = ::select(nfds, &ready, nullptr, nullptr, &timeout);
        GW_CHECK(count >= 0);
        return count == 1;
    }

    net::InetAddress address_{0, true};
    std::unique_ptr<net::Socket> listener_;
    std::optional<Peer> front_, upstream_;
};

}  // namespace gateway
