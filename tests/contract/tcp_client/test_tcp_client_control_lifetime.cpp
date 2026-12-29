// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "gamenet/core/net/Acceptor.h"
#include "gamenet/core/net/EventLoop.h"
#include "gamenet/core/net/InetAddress.h"
#include "gamenet/core/net/Socket.h"
#include "gamenet/core/net/TcpClient.h"
#include "gamenet/core/net/TcpConnection.h"

#include "../../../src/core/net/detail/EventLoopIocpAssociationHarness.h"
#include "support/LoopTest.h"
#include "support/TestAssert.h"
#include "support/ThreadHandoff.h"

#include <chrono>
#include <memory>
#include <optional>

using namespace std::chrono_literals;

namespace {

using namespace gamenet::net;

// CR0, tcp_client.intent.md and thread_affinity_rules.md. The peer keeps
// its write half open so EOF cannot stand in for the admitted disconnect.
enum class Cleanup { Control, RejectedOverwrite, Facade, Stop };

void verifyCommittedCleanup(Cleanup action) {
    EventLoop loop;
    Acceptor target(&loop, InetAddress(0, true), true);
    std::optional<Socket> peer;
    int up = 0;
    int down = 0;
    int terminal = 0;
    const auto expected = action == Cleanup::Stop
        ? TcpConnectionCloseReason::ForcedShutdown
        : TcpConnectionCloseReason::GracefulShutdown;
    TcpClient client(&loop, target.listenAddress(), "committed-cleanup");
    auto control = client.control();
    auto whenBothReady = [&] {
        if (!peer || !up) return;
        gamenet::test::runFromNonOwnerThread([&] {
            if (action == Cleanup::Facade) {
                GAMENET_TEST_ASSERT(client.tryDisconnect() == PostResult::Accepted);
            } else {
                GAMENET_TEST_ASSERT(control.tryConnect() == PostResult::Accepted);
                const auto result = action == Cleanup::Stop
                    ? control.tryStop() : control.tryDisconnect();
                GAMENET_TEST_ASSERT(result == PostResult::Accepted);
            }
        });
        // This ordinary task follows the lifecycle round or queued facade
        // request. Bound the test by forcing the original transport closed.
        loop.queueInLoop([&] {
            target.stop();
            auto current = client.connection();
            GAMENET_TEST_ASSERT(current && !current->disconnected());
            if (action == Cleanup::Stop) {
                GAMENET_TEST_ASSERT(current->connected() && !current->closeInfo());
            } else {
                const auto info = current->closeInfo();
                GAMENET_TEST_ASSERT(info && info->reason == expected);
            }
            GAMENET_TEST_ASSERT(current->tryForceClose() == PostResult::Accepted);
        });
        loop.quit();
        if (action == Cleanup::RejectedOverwrite) {
            gamenet::test::runFromNonOwnerThread([&] {
                GAMENET_TEST_ASSERT(control.tryConnect() == PostResult::Shutdown);
            });
        }
    };
    target.setNewConnectionCallback([&](SocketFd fd, const InetAddress&) {
        GAMENET_TEST_ASSERT(!peer);
        peer.emplace(fd);
        whenBothReady();
    });
    client.setConnectionCallback([&](const TcpConnectionPtr& conn) {
        GAMENET_TEST_ASSERT(loop.isInLoopThread() && client.connection() == conn);
        if (conn->connected()) {
            ++up;
            whenBothReady();
        } else {
            ++down;
        }
    });
    client.setCloseInfoCallback([&](const auto&, const TcpConnectionCloseInfo& info) {
        GAMENET_TEST_ASSERT(loop.isInLoopThread() && down == 1 && info.reason == expected);
        ++terminal;
    });
    target.listen();
    GAMENET_TEST_ASSERT(client.tryConnect() == PostResult::Accepted);
    gamenet::test::runLoopWithTimeout(loop, 5s, "control cleanup did not reach both endpoints");
    GAMENET_TEST_ASSERT(up == 1 && down == 1 && terminal == 1 && !client.connection());
    GAMENET_TEST_ASSERT(loop.attachedLifecycleNodeCount() == 1);
    GAMENET_TEST_ASSERT(loop.pendingLifecycleNodeCount() == 0);
    GAMENET_TEST_ASSERT(loop.callbackExceptionCount() == 0);
}

// On epoll the force-close can dispatch the down callback synchronously
// inside committed mailbox cleanup. IOCP may finish it in a later turn.
void verifyReentrantControlAfterQuit() {
    EventLoop loop;
    Acceptor target(&loop, InetAddress(0, true), true);
    std::optional<Socket> peer;
    TcpClient client(&loop, target.listenAddress(), "reentrant-control");
    auto control = client.control();
    int up = 0, down = 0, terminal = 0;
    const auto closeBoth = [&] {
        if (!peer || !up) return;
        const auto conn = client.connection();
        gamenet::test::runFromNonOwnerThread([&] {
            GAMENET_TEST_ASSERT(control.tryDisconnect() == PostResult::Accepted);
            GAMENET_TEST_ASSERT(conn->tryForceClose() == PostResult::Accepted);
        });
        loop.quit();
    };
    target.setNewConnectionCallback([&](SocketFd fd, const InetAddress&) {
        peer.emplace(fd);
        closeBoth();
    });
    client.setConnectionCallback([&](const TcpConnectionPtr& conn) {
        if (conn->connected()) {
            ++up;
            closeBoth();
        } else {
            ++down;
            GAMENET_TEST_ASSERT(loop.phase() != EventLoopPhase::Running && control.available());
            GAMENET_TEST_ASSERT(control.tryConnect() == PostResult::Shutdown);
            GAMENET_TEST_ASSERT(control.tryDisconnect() == PostResult::Shutdown);
            GAMENET_TEST_ASSERT(control.tryStop() == PostResult::Shutdown);
        }
    });
    client.setCloseInfoCallback([&](const auto&, const TcpConnectionCloseInfo& info) {
        GAMENET_TEST_ASSERT(down == 1 && info.reason == TcpConnectionCloseReason::ForcedShutdown);
        ++terminal;
    });
    target.listen();
    GAMENET_TEST_ASSERT(client.tryConnect() == PostResult::Accepted);
    gamenet::test::runLoopWithTimeout(loop, 5s, "reentrant control did not drain");
    target.stop();
    GAMENET_TEST_ASSERT(up == 1 && down == 1 && terminal == 1 && !client.connection());
    GAMENET_TEST_ASSERT(loop.pendingLifecycleNodeCount() == 0 && loop.callbackExceptionCount() == 0);
}

void verifyQuitDuringConnect(bool queued) {
    EventLoop loop;
    Acceptor target(&loop, InetAddress(0, true), true);
    ConnectorOptions options;
    options.enableRetry = true;
    options.connectTimeout = 1h;
    TcpClientControl control;
    {
        TcpClient client(&loop, target.listenAddress(), "quit-during-connect", options);
        control = client.control();
        client.setConnectionCallback([](const auto&) {
            GAMENET_TEST_FAIL("connection published after quit");
        });
        client.setTerminalConnectFailureCallback([](const auto&, auto) {
            GAMENET_TEST_FAIL("cancelled connect reported a failure");
        });
        if (queued) {
            gamenet::test::runFromNonOwnerThread([&] {
                GAMENET_TEST_ASSERT(client.tryConnect() == PostResult::Accepted);
            });
            GAMENET_TEST_ASSERT(loop.pendingFunctorCount() == 1);
        } else {
            GAMENET_TEST_ASSERT(client.tryConnect() == PostResult::Accepted);
        }
        loop.quit();
        GAMENET_TEST_ASSERT(client.tryConnect() == PostResult::Shutdown);
        GAMENET_TEST_ASSERT(control.tryStop() == PostResult::Shutdown);
        loop.loop();
        GAMENET_TEST_ASSERT(!client.connection() && loop.callbackExceptionCount() == 0);
        GAMENET_TEST_ASSERT(loop.pendingFunctorCount() == 0);
        GAMENET_TEST_ASSERT(loop.pendingLifecycleNodeCount() == 0);
        using Probe = detail::EventLoopIocpAssociationHarness;
        GAMENET_TEST_ASSERT(Probe::retainedCompletionCount(loop) == 0);
        GAMENET_TEST_ASSERT(Probe::outstandingCompletionCount(loop) == 0);
    }
    GAMENET_TEST_ASSERT(loop.attachedLifecycleNodeCount() == 0);
    GAMENET_TEST_ASSERT(!control.available() && control.tryStop() == PostResult::OwnerUnavailable);
}

void verifySaturatedMailbox() {
    EventLoop loop(EventLoopOptions{
        .maxPendingFunctors = 1,
        .reservedPendingFunctors = 1,
        .maxFunctorsPerIteration = 1,
    });
    Acceptor target(&loop, InetAddress(0, true), true);
    auto client = std::make_unique<TcpClient>(
        &loop, target.listenAddress(), "tcp-client-control-lifetime");
    auto control = client->control();
    client->setTerminalConnectFailureCallback([](const auto&, auto) {
        GAMENET_TEST_FAIL("superseded mailbox connect ran");
    });

    GAMENET_TEST_ASSERT(loop.attachedLifecycleNodeCount() == 1);
    loop.queueInLoop([] {});
    loop.queueInLoop([&] {
        GAMENET_TEST_ASSERT(!client->connection() && loop.pendingLifecycleNodeCount() == 0);
        client.reset();
        GAMENET_TEST_ASSERT(loop.attachedLifecycleNodeCount() == 0);
        GAMENET_TEST_ASSERT(control.tryConnect() == PostResult::OwnerUnavailable);
        GAMENET_TEST_ASSERT(control.tryDisconnect() == PostResult::OwnerUnavailable);
        GAMENET_TEST_ASSERT(control.tryStop() == PostResult::OwnerUnavailable);
        loop.quit();
    });
    GAMENET_TEST_ASSERT(loop.pendingFunctorCount() == 2);
    gamenet::test::runFromNonOwnerThread([&] {
        GAMENET_TEST_ASSERT(client->tryStop() == PostResult::QueueFull);
        GAMENET_TEST_ASSERT(control.tryConnect() == PostResult::Accepted);
        GAMENET_TEST_ASSERT(control.tryStop() == PostResult::Accepted);
    });
    GAMENET_TEST_ASSERT(loop.pendingLifecycleNodeCount() == 1);
    GAMENET_TEST_ASSERT(loop.mergedLifecycleSignalCount() == 1);

    gamenet::test::runLoopWithTimeout(
        loop,
        2s,
        "TcpClientControl did not coalesce or detach deterministically");
    GAMENET_TEST_ASSERT(!client && loop.callbackExceptionCount() == 0);
}

}  // namespace

int main() {
    verifyCommittedCleanup(Cleanup::Control);
    verifyCommittedCleanup(Cleanup::RejectedOverwrite);
    verifyCommittedCleanup(Cleanup::Facade);
    verifyCommittedCleanup(Cleanup::Stop);
    verifyReentrantControlAfterQuit();
    verifyQuitDuringConnect(true);
    verifyQuitDuringConnect(false);
    verifySaturatedMailbox();
}
