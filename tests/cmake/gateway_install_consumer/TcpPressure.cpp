// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Gateway.h"

namespace gateway {
namespace {

constexpr std::size_t low = 16 * 1024;
constexpr std::size_t high = 64 * 1024;
constexpr std::size_t frame = bulkBytes + sizeof(std::uint32_t);
constexpr std::size_t connectionLimit = frame + 4096;
constexpr std::size_t loopLimit = connectionLimit + 4096;
constexpr std::size_t serverLimit = 2 * loopLimit;
constexpr std::size_t globalLimit = 2 * serverLimit;

void checkScope(const net::TcpOutputMemoryBudgetSnapshot& scope, std::size_t limit) {
    GW_CHECK(scope.pendingBytes <= limit && scope.peakPendingBytes <= limit);
    GW_CHECK(scope.rejectedReservations == 0 && !scope.overloaded);
}

}  // namespace

void Gateway::configurePressure() {
    management_.assertInLoopThread();
    server_.setConnectionBackpressureOptions({
        .lowWaterMarkBytes = low, .highWaterMarkBytes = high, .hardLimitBytes = connectionLimit});
    server_.setOutputMemoryOptions({
        .loop = {loopLimit, low},
        .server = {serverLimit, low},
        .global = std::make_shared<net::TcpOutputMemoryBudget>(
            net::TcpOutputMemoryBudgetOptions{globalLimit, low})});
    server_.setHighWaterMarkCallback([this](const auto& connection, std::size_t buffered) {
        connection->getLoop()->assertInLoopThread();
        GW_CHECK(buffered >= high && buffered <= connectionLimit);
        std::printf("high-water buffered=%zu threshold=%zu pending=%zu paused=%d\n", buffered, high,
                    connection->pendingOutputBytes(), connection->readingPausedByBackpressure());
        GW_CHECK(connection->readingPausedByBackpressure());
        GW_CHECK(highWater_.fetch_add(1) == 0);
    }, high);
}

void Gateway::checkDrainedConnection(const net::TcpConnectionPtr& conn, Id id) const {
    conn->getLoop()->assertInLoopThread();
    const auto scope = conn->outputMemorySnapshot();
    checkScope(scope, connectionLimit);
    GW_CHECK(scope.pendingBytes == 0 && scope.peakPendingBytes != 0);
    std::printf("tcp closed transport=%llu pending=0 peak=%zu limit=%zu\n",
                static_cast<unsigned long long>(id), scope.peakPendingBytes, connectionLimit);
}

void Gateway::checkOutputBudgets(bool paused) const {
    management_.assertInLoopThread();
    const auto stats = server_.outputMemoryStats();
    GW_CHECK(highWater_ == 1 && stats.global && stats.loops.size() == 2);
    checkScope(stats.server, serverLimit);
    checkScope(*stats.global, globalLimit);
    // Snapshots are independent. Do not assume an atomic, exact sum across
    // scopes while the kernel can still complete a partial write.
    std::size_t pressuredLoops = 0;
    for (const auto& loop : stats.loops) {
        checkScope(loop, loopLimit);
        GW_CHECK(loop.peakPendingBytes != 0);
        std::printf("tcp loop pending=%zu peak=%zu limit=%zu\n",
                    loop.pendingBytes, loop.peakPendingBytes, loopLimit);
        if (loop.pendingBytes >= high) ++pressuredLoops;
        if (!paused) GW_CHECK(loop.pendingBytes == 0);
    }
    GW_CHECK(pressuredLoops == (paused ? 1U : 0U));
    for (const auto& scope : {stats.server, *stats.global}) {
        GW_CHECK(scope.peakPendingBytes >= high);
        GW_CHECK(paused ? scope.pendingBytes >= high : scope.pendingBytes == 0);
    }
    std::printf("tcp scopes pressuredLoops=%zu server=%zu global=%zu peaks=%zu/%zu\n",
                pressuredLoops, stats.server.pendingBytes, stats.global->pendingBytes,
                stats.server.peakPendingBytes, stats.global->peakPendingBytes);
}

std::future<void> Gateway::checkSlowReader(bool paused) const {
    management_.assertInLoopThread();
    checkOutputBudgets(paused);
    const auto slow = sessions_.findByPlayer("slow");
    const auto healthy = sessions_.findByPlayer(options_.rebindUnderPressure() ? "alice" : "healthy");
    GW_CHECK(slow && healthy);
    const auto id = slow->transportId().value;
    GW_CHECK(owners_.at(id) != owners_.at(healthy->transportId().value));
    const auto& client = clients_.at(id);
    // Hand a value-only completion back to the coordinator. M never blocks
    // on the network owner and the task cannot retain the connection.
    auto probe = std::make_shared<std::packaged_task<void()>>(
        [weak = client.connection, paused, id] {
            const auto connection = weak.lock();
            GW_CHECK(connection && connection->connected());
            connection->getLoop()->assertInLoopThread();
            const auto snapshot = connection->outputMemorySnapshot();
            checkScope(snapshot, connectionLimit);
            GW_CHECK(snapshot.peakPendingBytes >= high);
            GW_CHECK(connection->readingPausedByBackpressure() == paused);
            GW_CHECK(paused ? snapshot.pendingBytes >= high : snapshot.pendingBytes == 0);
            std::printf("slow transport=%llu paused=%d pending=%zu peak=%zu\n",
                        static_cast<unsigned long long>(id), paused,
                        snapshot.pendingBytes, snapshot.peakPendingBytes);
        });
    auto done = probe->get_future();
    GW_CHECK(client.endpoint->ownerExecutor().post([probe] { (*probe)(); }) == net::PostResult::Accepted);
    return done;
}

}  // namespace gateway
