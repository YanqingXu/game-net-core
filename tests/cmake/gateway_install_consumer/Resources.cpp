// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Scenario.h"

#include <algorithm>
#ifdef _WIN32
#include <windows.h>
#endif

namespace gateway {

void Scenario::sample(const char* point) {
    if (!resources_) return;
    const std::string_view kind(point);
    const auto values = kind == "end" ? std::string{} : on(management_, [&] {
        return gateway_->resourceSnapshot(kind != "load");
    });
    char heap[64]{};
#ifdef GATEWAY_SOAK_STORAGE
    char storageRecord[96]{};
    storage::snapshot(storageRecord, sizeof(storageRecord));
#endif
#ifdef GATEWAY_PAGE_PROBE
    inspectPages(sample_);
#endif
#ifdef _WIN32
    // The default heap is one contributor to process-wide Private Bytes.
    // This read-only diagnostic runs on the coordinator, after M has returned.
    if (kind == "quiet") {
        HEAP_SUMMARY info{};
        info.cb = sizeof(info);
        GW_CHECK(::HeapSummary(::GetProcessHeap(), 0, &info));
        const int n = std::snprintf(heap, sizeof(heap), " heap=%zu/%zu", info.cbAllocated, info.cbCommitted);
        GW_CHECK(n > 0 && static_cast<std::size_t>(n) < sizeof(heap));
    }
#endif
#ifdef GATEWAY_ALLOCATION_PROBE
    probe::sample(sample_);
#endif
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - origin_);
#ifdef GATEWAY_SOAK_STORAGE
    std::printf("ol4 sample=%zu point=%s ms=%lld%s%s%s\n", sample_++, point,
                static_cast<long long>(ms.count()), values.c_str(), heap, storageRecord);
#else
    std::printf("ol4 sample=%zu point=%s ms=%lld%s%s\n", sample_++, point,
                static_cast<long long>(ms.count()), values.c_str(), heap);
#endif
    GW_CHECK(std::fflush(stdout) == 0 && !std::ferror(stdout));
    GW_CHECK(std::getchar() == '\n');
}

// Called on the increasing transitions, before any retirement or pruning.
// No copy of a client, session, callback or progress object survives here.
void Gateway::trackResources() {
    management_.assertInLoopThread();
    GW_CHECK(owners_.size() == connections_.size() && connections_.size() == endpoints_.size());
    GW_CHECK(players_.size() <= owners_.size() && scheduled_.size() <= options_.targets() && delivered_.size() <= options_.targets());
    GW_CHECK(timers_.empty() && late_.empty() && seen_.batches.empty() && seen_.continuations.empty());
    peaks_.connections = std::max(peaks_.connections, clients_.size());
    peaks_.sessions = std::max(peaks_.sessions, sessions_.size());
    peaks_.work = std::max(peaks_.work, seen_.submitted - seen_.outputs);
    peaks_.transports = std::max(peaks_.transports, owners_.size());
    peaks_.guests = std::max(peaks_.guests, guestSessions_.size());
    peaks_.progress = std::max(peaks_.progress, progress_.size() + (seed_ ? 1U : 0U));
    peaks_.weak = std::max(peaks_.weak, connections_.size() + endpoints_.size() + guestSessions_.size());
}

std::string Gateway::resourceSnapshot(bool quiet) {
    management_.assertInLoopThread();
    GW_CHECK(options_.resources && options_.sustainedOutput() && running_);
    trackResources();
    const auto q = logic_->queueSnapshot();
    const auto cast = dispatcher_.outstandingStats();
    const auto output = server_.outputMemoryStats();
    GW_CHECK(output.global && output.loops.size() == 2 && q.accepting && cast.global.accepting);
    std::size_t ownerTasks = 0, ownerBytes = 0;
    for (const auto& budget : cast.owners) {
        ownerTasks = std::max(ownerTasks, budget.peakTasks);
        ownerBytes = std::max(ownerBytes, budget.peakBytes);
        if (quiet) GW_CHECK(!budget.tasks && !budget.bytes);
    }
    std::size_t connPending = 0, connPeak = 0, loopPending = 0, loopPeak = 0;
    std::size_t framing = 0, frames = 0, bytes = 0;
    for (const auto& [id, client] : clients_) {
        auto conn = client.connection.lock();
        GW_CHECK(conn && client.binding.isCurrent());
        const auto budget = conn->outputMemorySnapshot();
        connPending = std::max(connPending, budget.pendingBytes);
        connPeak = std::max(connPeak, budget.peakPendingBytes);
        framing += client.buffered;
        frames += client.pending.size();
        bytes += client.bytes;
    }
    for (const auto& loop : output.loops) {
        loopPending = std::max(loopPending, loop.pendingBytes);
        loopPeak = std::max(loopPeak, loop.peakPendingBytes);
    }
    const auto slots = connections_.capacity() + endpoints_.capacity() + players_.capacity() +
                       guestSessions_.capacity() + progress_.capacity() + timers_.capacity();
    const auto work = seen_.submitted - seen_.outputs;
    const auto progress = progress_.size() + (seed_ ? 1U : 0U);
    // Independent public snapshots. Do not sum different output scopes.
    char record[448];
    const auto size = std::snprintf(record, sizeof(record),
        " live=%zu/%zu/%zu input=%zu/%zu/%zu/%zu queue=%zu/%zu/%zu cast=%zu/%zu"
        " output=%zu/%zu/%zu/%zu observer=%zu/%zu/%zu/%zu/%zu/%zu/%zu"
        " phase=%zu/%zu/%zu/%zu/%zu/%zu/%zu/%zu"
        " queuePeak=%zu/%zu castPeak=%zu/%zu/%zu/%zu outputPeak=%zu/%zu/%zu/%zu",
        clients_.size(), sessions_.size(), server_.connectionCount(),
        framing, frames, bytes, timers_.size(), q.depth, q.queuedBytes, work,
        cast.global.tasks, cast.global.bytes,
        connPending, loopPending, output.server.pendingBytes, output.global->pendingBytes,
        owners_.size(), guestSessions_.size(), progress, slots, players_.size(),
        scheduled_.size(), delivered_.size(),
        peaks_.connections, peaks_.sessions, peaks_.work, peaks_.framing,
        peaks_.transports, peaks_.guests, peaks_.progress, peaks_.weak,
        q.depthHighWatermark, q.bytesHighWatermark,
        ownerTasks, ownerBytes, cast.global.peakTasks, cast.global.peakBytes,
        connPeak, loopPeak, output.server.peakPendingBytes, output.global->peakPendingBytes);
    GW_CHECK(size > 0 && static_cast<std::size_t>(size) < sizeof(record));
    if (quiet) {
        peaks_ = {};
        trackResources();
    }
    return std::string(record, static_cast<std::size_t>(size));
}

}  // namespace gateway
