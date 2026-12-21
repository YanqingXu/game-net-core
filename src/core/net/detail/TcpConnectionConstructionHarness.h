// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#pragma once

// Source-private deterministic seams for accepted-fd setup and publication.

#include <functional>

namespace gamenet::net {
class TcpConnection;
}

namespace gamenet::net::detail {

void injectNextTcpConnectionConstructionFailureForTesting() noexcept;
bool consumeTcpConnectionConstructionFailureForTesting(
    bool connectionSocketOwnsFd) noexcept;
bool tcpConnectionConstructionFailureWasConsumedForTesting() noexcept;
bool tcpConnectionConstructionFailureObservedSocketOwnerForTesting() noexcept;

class TcpConnectionConstructionHarness final {
public:
    TcpConnectionConstructionHarness() = delete;

    // Test builds only. One-shot on the calling owner thread, after Channel
    // and lifecycle registration but before the publication lock is taken.
    static void beforeNextPublication(std::function<void(TcpConnection&)> callback);

    static void failNextBeforeSocketClaim() noexcept {
        injectNextTcpConnectionConstructionFailureForTesting();
    }

    static bool failureWasConsumed() noexcept {
        return tcpConnectionConstructionFailureWasConsumedForTesting();
    }

    static bool failureObservedSocketOwner() noexcept {
        return tcpConnectionConstructionFailureObservedSocketOwnerForTesting();
    }
};

}  // namespace gamenet::net::detail
