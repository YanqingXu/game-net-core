// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "gamenet/core/net/Buffer.h"
#include "gamenet/core/net/EventLoop.h"
#include "gamenet/core/net/InetAddress.h"
#include "gamenet/core/net/TcpClient.h"
#include "gamenet/core/net/TcpConnection.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

struct ClientArgs {
    std::string ip;
    std::uint16_t port{7000};
    std::string message{"hello"};
};

enum class ReplyStatus { Waiting, Matched, Failed };

[[noreturn]] void printUsageAndExit() {
    std::cerr << "usage: echo_client <ip> <port> [message]\n";
    std::exit(2);
}

std::uint16_t parsePort(const std::string& portText) {
    std::size_t consumed = 0;
    const int port = std::stoi(portText, &consumed);
    if (consumed != portText.size() || port <= 0 || port > 65535) {
        throw std::out_of_range("port out of range");
    }
    return static_cast<std::uint16_t>(port);
}

ClientArgs parseArgs(int argc, char* argv[]) {
    if (argc < 3 || argc > 4) {
        printUsageAndExit();
    }

    try {
        ClientArgs args;
        args.ip = argv[1];
        args.port = parsePort(argv[2]);
        if (argc == 4) {
            args.message = argv[3];
        }
        return args;
    } catch (const std::exception&) {
        printUsageAndExit();
    }
}

}  // namespace

int main(int argc, char* argv[]) {
    const ClientArgs args = parseArgs(argc, argv);
    std::string_view remaining(args.message);
    ReplyStatus status = ReplyStatus::Waiting;

    gamenet::net::EventLoop loop;
    gamenet::net::TcpClient client(&loop, gamenet::net::InetAddress(args.ip, args.port), "echo_client");

    const auto finish = [&](ReplyStatus result, const gamenet::net::TcpConnectionPtr& connection) {
        if (status != ReplyStatus::Waiting) {
            return;
        }
        status = result;
        if (result == ReplyStatus::Matched) {
            std::cout << args.message << '\n';
            connection->shutdown();
        } else if (connection && connection->connected()) {
            connection->forceClose();
        }
        client.stop();
        loop.quit();
    };

    client.setConnectionCallback([&, finish](const gamenet::net::TcpConnectionPtr& connection) {
        if (connection->connected()) {
            std::cout << "connected " << connection->peerAddress().toIpPort() << '\n';
            if (connection->trySend(args.message) !=
                gamenet::net::TcpSendResult::Accepted) {
                std::cerr << "echo request was not admitted\n";
                finish(ReplyStatus::Failed, connection);
            } else if (remaining.empty()) {
                finish(ReplyStatus::Matched, connection);
            }
            return;
        }

        std::cout << "disconnected\n";
        if (status == ReplyStatus::Waiting) {
            std::cerr << "connection closed before the full echo arrived\n";
            finish(ReplyStatus::Failed, connection);
        }
    });

    client.setMessageCallback([&, finish](const gamenet::net::TcpConnectionPtr& connection,
                                           gamenet::net::Buffer* buffer) {
        const auto count = buffer->readableBytes();
        const bool matches = remaining.starts_with(std::string_view(buffer->peek(), count));
        buffer->retrieveAll();
        if (status != ReplyStatus::Waiting) {
            return;
        }
        if (!matches) {
            std::cerr << "echo reply differs from the request\n";
            finish(ReplyStatus::Failed, connection);
            return;
        }
        remaining.remove_prefix(count);
        if (remaining.empty()) {
            finish(ReplyStatus::Matched, connection);
        }
    });

    loop.runAfter(std::chrono::seconds(5), [&, finish] {
        if (status == ReplyStatus::Waiting) {
            std::cerr << "echo_client timed out\n";
            finish(ReplyStatus::Failed, nullptr);
        }
    });

    client.connect();
    loop.loop();

    return status == ReplyStatus::Matched ? 0 : 1;
}
