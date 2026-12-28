// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Gateway.h"

#include <functional>

namespace gateway {
namespace {

constexpr std::size_t low = 16 * 1024;
constexpr std::size_t high = 64 * 1024;
constexpr std::size_t frame = bulkBytes + sizeof(std::uint32_t);
constexpr std::size_t connectionLimit = frame + 4096;
constexpr std::size_t loopLimit = connectionLimit + 4096;
constexpr std::size_t serverLimit = 2 * loopLimit;
constexpr std::size_t globalLimit = 2 * serverLimit;
#ifdef _WIN32
// The largest inbound burst is two framed 32-byte commands. The 4 MiB
// slow-reader frame is outbound only. Keep the existing GW cases intact.
constexpr std::size_t isolationInput = 1024;
static_assert(isolationInput >= 2 * (32 + sizeof(std::uint32_t)));
#endif

void checkScope(const net::TcpOutputMemoryBudgetSnapshot& scope, std::size_t limit) {
    GW_CHECK(scope.pendingBytes <= limit && scope.peakPendingBytes <= limit);
    GW_CHECK(scope.rejectedReservations == 0 && !scope.overloaded);
}

}  // namespace

void Gateway::configurePressure() {
    management_.assertInLoopThread();
    net::TcpConnectionBackpressureOptions pressure{
        .lowWaterMarkBytes = low, .highWaterMarkBytes = high, .hardLimitBytes = connectionLimit};
#ifdef _WIN32
    if (options_.sustainedOutput()) pressure.maxInputBufferBytes = isolationInput;
#endif
    server_.setConnectionBackpressureOptions(pressure);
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
        const auto previous = highWater_.fetch_add(1);
        GW_CHECK(options_.sustainedOutput() || previous == 0);
    }, high);
}

void Gateway::checkDrainedConnection(const net::TcpConnectionPtr& conn, Id id) const {
    conn->getLoop()->assertInLoopThread();
#ifdef _WIN32
    if (options_.sustainedOutput()) {
        const auto storage = conn->memoryRetentionSnapshot();
        GW_CHECK(storage.peakTransportReadStorageBytes == isolationInput);
        GW_CHECK(storage.transportReadStorageBytes == 0);
    }
#endif
    const auto scope = conn->outputMemorySnapshot();
    checkScope(scope, connectionLimit);
    GW_CHECK(scope.pendingBytes == 0 && scope.peakPendingBytes != 0);
    std::printf("tcp closed transport=%llu pending=0 peak=%zu limit=%zu\n",
                static_cast<unsigned long long>(id), scope.peakPendingBytes, connectionLimit);
}

void Gateway::checkOutputBudgets(bool paused) const {
    management_.assertInLoopThread();
    const auto stats = server_.outputMemoryStats();
    GW_CHECK((options_.sustainedOutput() ? highWater_ > 0 : highWater_ == 1) && stats.global && stats.loops.size() == 2);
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
    GW_CHECK(slow);
    const auto id = slow->transportId().value;
    if (options_.sustainedOutput()) {
        const auto worker = owners_.at(id);
        const auto same = worker == owners_.at(1) ? 1U : 2U;
        GW_CHECK(worker == owners_.at(same) && worker != owners_.at(3 - same));
        std::printf("ol3 slow=%llu owner=%zu same=%u other=%u\n",
                    static_cast<unsigned long long>(id), std::hash<std::thread::id>{}(worker), same, 3 - same);
    } else {
        const auto healthy = sessions_.findByPlayer(options_.rebindUnderPressure() ? "alice" : "healthy");
        GW_CHECK(healthy && owners_.at(id) != owners_.at(healthy->transportId().value));
    }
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
