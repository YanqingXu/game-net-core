// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "gamenet/core/net/Acceptor.h"
#include "gamenet/core/net/EventLoop.h"
#include "gamenet/core/net/Socket.h"
#include "gamenet/core/net/TcpClient.h"
#include "gamenet/core/net/TcpConnection.h"

#include "../../../src/core/net/detail/TcpConnectionConstructionHarness.h"
#include "support/LoopTest.h"
#include "support/TestAssert.h"
#include "support/ThreadHandoff.h"

#include <chrono>
#include <optional>

using namespace std::chrono_literals;

namespace {

using namespace gamenet::net;

enum class Scenario {
    Direct,
    Facade,
    NonOwnerShutdown,
    RejectedThenQueued,
    QueuedAtDisconnect,
    StopBeforeDispatch,
    StopAfterDispatch,
    ForceClose,
};

void verify(Scenario scenario) {
    EventLoop loop(EventLoopOptions{.maxPendingFunctors = 8, .maxFunctorsPerIteration = 8});
    Acceptor acceptor(&loop, InetAddress(0, true), true);
    TcpClient client(&loop, acceptor.listenAddress(), "reconnect-during-close");
    const bool cancel = scenario == Scenario::StopBeforeDispatch ||
                        scenario == Scenario::StopAfterDispatch;
    const int expected = cancel ? 1 : 2;
    int up = 0;
    int down = 0;
    int accepted = 0;
    bool releasePeer = false;
    bool provisionalChecked = false;
    std::optional<Socket> peer;

    // A raw peer holds EOF until both owner and producer requests have run.
    acceptor.setNewConnectionCallback([&](SocketFd fd, const InetAddress&) {
        GAMENET_TEST_ASSERT(!peer);
        peer.emplace(fd);
        ++accepted;
        GAMENET_TEST_ASSERT(accepted <= expected);
    });
    client.setTerminalConnectFailureCallback([](const InetAddress&, ConnectorEvent) {
        GAMENET_TEST_FAIL("unexpected terminal connect failure");
    });

    auto checkCoalesced = [&] {
        const auto before = loop.pendingFunctorCount();
        gamenet::test::runFromNonOwnerThread([&] {
            GAMENET_TEST_ASSERT(client.tryConnect() == PostResult::Accepted);
        });
        GAMENET_TEST_ASSERT(loop.pendingFunctorCount() == before);
    };
    detail::TcpConnectionConstructionHarness::beforeNextPublication(
        [&](TcpConnection& conn) {
            GAMENET_TEST_ASSERT(!conn.connected() && !conn.disconnected());
            checkCoalesced();
            provisionalChecked = true;
        });

    auto queueReplacement = [&] {
        const auto before = loop.pendingFunctorCount();
        gamenet::test::runFromNonOwnerThread([&] {
            GAMENET_TEST_ASSERT(client.tryConnect() == PostResult::Accepted);
        });
        GAMENET_TEST_ASSERT(loop.pendingFunctorCount() == before + 1);
        checkCoalesced();
        if (scenario == Scenario::StopBeforeDispatch) {
            GAMENET_TEST_ASSERT(client.tryStop() == PostResult::Accepted);
        }
        if (scenario != Scenario::QueuedAtDisconnect) {
            loop.queueInLoop([&] { releasePeer = true; });
        }
    };

    client.setConnectionCallback([&](const TcpConnectionPtr& conn) {
        GAMENET_TEST_ASSERT(loop.isInLoopThread());
        GAMENET_TEST_ASSERT(client.connection() == conn);
        if (!conn->connected()) {
            ++down;
            GAMENET_TEST_ASSERT(down == up);
            if (down == 1 && scenario == Scenario::QueuedAtDisconnect) {
                // The close callback removes the old connection on this
                // stack, before the admitted replacement can execute.
                queueReplacement();
            }
            if (down == expected) {
                // Leave the listener open for a stale restart after removal.
                loop.runAfter(20ms, [&] { loop.quit(); });
            }
            return;
        }
        ++up;
        GAMENET_TEST_ASSERT(up == down + 1 && up <= expected);
        if (up == 2) {
            conn->shutdown();
            releasePeer = true;
            return;
        }
        checkCoalesced();
        if (scenario == Scenario::ForceClose) {
            return;  // wait for accept before forcing the first connection
        }
        if (scenario == Scenario::Facade) {
            GAMENET_TEST_ASSERT(client.tryDisconnect() == PostResult::Accepted);
        } else if (scenario == Scenario::NonOwnerShutdown) {
            gamenet::test::runFromNonOwnerThread([&] {
                GAMENET_TEST_ASSERT(conn->tryShutdown() == PostResult::Accepted);
            });
            GAMENET_TEST_ASSERT(conn->connected() && conn->closeInfo().has_value());
        } else {
            conn->shutdown();
        }

        if (scenario == Scenario::QueuedAtDisconnect) {
            releasePeer = true;
        } else if (scenario == Scenario::RejectedThenQueued) {
            while (loop.tryQueueInLoop([] {})) {}
            gamenet::test::runFromNonOwnerThread([&] {
                GAMENET_TEST_ASSERT(client.tryConnect() == PostResult::QueueFull);
            });
            loop.queueInLoop(queueReplacement);
        } else if (scenario == Scenario::StopBeforeDispatch) {
            queueReplacement();
        } else {
            GAMENET_TEST_ASSERT(client.tryConnect() == PostResult::Accepted);
            checkCoalesced();
            if (scenario == Scenario::StopAfterDispatch) {
                GAMENET_TEST_ASSERT(client.tryStop() == PostResult::Accepted);
            }
            releasePeer = true;
        }
    });

    acceptor.listen();
    GAMENET_TEST_ASSERT(!client.retry());
    GAMENET_TEST_ASSERT(client.tryConnect() == PostResult::Accepted);
    loop.runEvery(1ms, [&] {
        if (!peer || up != accepted) {
            return;
        }
        if (scenario == Scenario::ForceClose && up == 1) {
            const auto old = client.connection();
            old->forceClose();
            GAMENET_TEST_ASSERT(client.tryConnect() == PostResult::Accepted);
            checkCoalesced();
            releasePeer = true;
        }
        if (releasePeer) {
            releasePeer = false;
            peer.reset();
        }
    });
    gamenet::test::runLoopWithTimeout(loop, 3s, "accepted replacement lost during close");
    acceptor.stop();
    GAMENET_TEST_ASSERT(provisionalChecked);
    GAMENET_TEST_ASSERT(up == expected && down == expected && accepted == expected);
    GAMENET_TEST_ASSERT(!peer && !client.connection());
}

}  // namespace

int main() {
    verify(Scenario::Direct);
    verify(Scenario::Facade);
    verify(Scenario::NonOwnerShutdown);
    verify(Scenario::RejectedThenQueued);
    verify(Scenario::QueuedAtDisconnect);
    verify(Scenario::StopBeforeDispatch);
    verify(Scenario::StopAfterDispatch);
    verify(Scenario::ForceClose);
}
