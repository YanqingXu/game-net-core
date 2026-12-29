// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "gamenet/core/net/Acceptor.h"
#include "gamenet/core/net/Buffer.h"
#include "gamenet/core/net/EventLoop.h"
#include "gamenet/core/net/InetAddress.h"
#include "gamenet/core/net/Socket.h"
#include "gamenet/core/net/SocketsOps.h"
#include "gamenet/core/net/TcpClient.h"
#include "gamenet/core/net/TcpConnection.h"
#include "gamenet/core/net/TcpServer.h"

#include "support/LoopTest.h"
#include "support/TestAssert.h"

#include <chrono>
#include <optional>

using namespace std::chrono_literals;

namespace {

using namespace gamenet::net;

enum class Recovery { Automatic, Explicit };

// CR0, tcp_client.intent.md. Advance on bytes actually read from each
// transport. Keep the old object only as a witness for a late producer.
void verifyReplacement(Recovery recovery) {
    EventLoop loop;
    Acceptor target(&loop, InetAddress(0, true), true);
    std::optional<Socket> peer;
    TcpConnectionPtr retired;
    std::weak_ptr<TcpConnection> first;
    int accepted = 0;
    int up = 0;
    int down = 0;
    int closed = 0;
    int receipts = 0;
    ConnectorOptions options;
    options.enableRetry = true;
    options.initRetryDelay = options.maxRetryDelay = 1h;
    TcpClient client(&loop, target.listenAddress(), "replacement", options);
    target.setNewConnectionCallback([&](SocketFd fd, const InetAddress&) {
        GAMENET_TEST_ASSERT(!peer && accepted < 2);
        peer.emplace(fd);
        const char byte = ++accepted == 1 ? 'A' : 'B';
        GAMENET_TEST_ASSERT(sockets::write(fd, &byte, 1) == 1);
    });
    client.setTerminalConnectFailureCallback([](const auto&, auto) {
        GAMENET_TEST_FAIL("unexpected terminal failure during replacement");
    });
    client.setConnectionCallback([&](const TcpConnectionPtr& conn) {
        GAMENET_TEST_ASSERT(loop.isInLoopThread() && client.connection() == conn);
        if (conn->connected()) {
            GAMENET_TEST_ASSERT(up == closed && up < 2);
            ++up;
            if (up == 1) {
                first = conn;
            } else {
                GAMENET_TEST_ASSERT(retired && conn != retired && retired == first.lock());
                GAMENET_TEST_ASSERT(retired->trySend("late") == TcpSendResult::Closed);
                GAMENET_TEST_ASSERT(retired->tryForceClose() == PostResult::Shutdown);
                GAMENET_TEST_ASSERT(retired->pendingOutputBytes() == 0);
                retired.reset();
            }
        } else {
            ++down;
            GAMENET_TEST_ASSERT(down == up && down == receipts && down == closed + 1);
        }
    });
    client.setMessageCallback([&](const TcpConnectionPtr& conn, Buffer* input) {
        GAMENET_TEST_ASSERT(loop.isInLoopThread() && client.connection() == conn);
        ++receipts;
        GAMENET_TEST_ASSERT(up == receipts && accepted == receipts);
        GAMENET_TEST_ASSERT(input->retrieveAllAsString() == (receipts == 1 ? "A" : "B"));
        if (receipts == 2) {
            GAMENET_TEST_ASSERT(client.tryDisconnect() == PostResult::Accepted);
        }
        peer.reset();
    });
    client.setCloseInfoCallback([&](const auto& conn, const TcpConnectionCloseInfo& info) {
        GAMENET_TEST_ASSERT(loop.isInLoopThread() && client.connection() == conn);
        GAMENET_TEST_ASSERT(conn->closeInfo() == info && conn->disconnected());
        ++closed;
        GAMENET_TEST_ASSERT(closed == down);
        if (closed == 1) {
            GAMENET_TEST_ASSERT(info.reason == TcpConnectionCloseReason::PeerEof);
            retired = conn;
            if (recovery == Recovery::Explicit) {
                GAMENET_TEST_ASSERT(client.tryConnect() == PostResult::Accepted);
                GAMENET_TEST_ASSERT(client.tryConnect() == PostResult::Accepted);
                GAMENET_TEST_ASSERT(client.tryDisableRetry() == PostResult::Accepted);
            }
            return;
        }
        GAMENET_TEST_ASSERT(info.reason == TcpConnectionCloseReason::GracefulShutdown);
        loop.queueInLoop([&] {
            GAMENET_TEST_ASSERT(!client.connection() && first.expired());
            target.stop();
            loop.quit();
        });
    });
    target.listen();
    GAMENET_TEST_ASSERT(client.tryConnect() == PostResult::Accepted);
    gamenet::test::runLoopWithTimeout(loop, 5s, "expected one immediate replacement");
    GAMENET_TEST_ASSERT(accepted == 2 && receipts == 2 && closed == 2);
    GAMENET_TEST_ASSERT(loop.callbackExceptionCount() == 0);
}

void verifyGracefulClose() {
    gamenet::net::EventLoop loop;
    gamenet::net::TcpServer server(
        &loop,
        gamenet::net::InetAddress(0, true),
        "close-reason-server");
    gamenet::net::TcpClient client(
        &loop,
        server.listenAddress(),
        "close-reason-client");

    std::optional<gamenet::net::TcpConnectionCloseInfo> serverClose;
    std::optional<gamenet::net::TcpConnectionCloseInfo> clientClose;
    server.setCloseInfoCallback(
        [&](const auto&, gamenet::net::TcpConnectionCloseInfo info) {
            GAMENET_TEST_ASSERT(loop.isInLoopThread());
            serverClose = info;
        });
    client.setCloseInfoCallback(
        [&](const auto&, gamenet::net::TcpConnectionCloseInfo info) {
            GAMENET_TEST_ASSERT(loop.isInLoopThread());
            clientClose = info;
        });
    client.setConnectionCallback(
        [&](const gamenet::net::TcpConnectionPtr& connection) {
            if (connection->connected()) {
                GAMENET_TEST_ASSERT(
                    client.tryDisconnect() ==
                    gamenet::net::PostResult::Accepted);
            }
        });

    server.start();
    client.connect();

    const auto completionTimer = loop.runEvery(1ms, [&] {
        if (!serverClose || !clientClose) {
            return;
        }
        GAMENET_TEST_ASSERT(
            serverClose->reason ==
            gamenet::net::TcpConnectionCloseReason::PeerEof);
        GAMENET_TEST_ASSERT(
            clientClose->reason ==
            gamenet::net::TcpConnectionCloseReason::GracefulShutdown);
        client.stop();
        server.stop();
        loop.quit();
    });

    gamenet::test::runLoopWithTimeout(
        loop,
        3s,
        "structured close reason did not reach TcpServer and TcpClient");
    loop.cancel(completionTimer);
}

}  // namespace

int main() {
    verifyReplacement(Recovery::Automatic);
    verifyReplacement(Recovery::Explicit);
    verifyGracefulClose();
}
