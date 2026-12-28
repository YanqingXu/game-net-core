// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

// Opt-in Windows diagnostic executable only. No library allocation hooks.
#include "Gateway.h"

#include <algorithm>
#include <new>
#include <windows.h>
#include <psapi.h>

namespace {
using namespace gateway;
using Address = std::uintptr_t;

struct Range {
    Address first{};
    std::size_t size{};
    bool live{};
};

struct Ledger {
    std::array<Range, bulkBytes / blockBytes> ranges{};
    std::size_t count{}, freed{}, bytes{}, released{}, peak{};
};

constinit Ledger current;
constinit SRWLOCK guard = SRWLOCK_INIT;
constinit std::atomic<unsigned> active{};
thread_local bool tracking{};
std::size_t segmentSize{};

void registerPayload(void* memory, std::size_t bytes) noexcept {
    if (!tracking || bytes < segmentSize) return;
    AcquireSRWLockExclusive(&guard);
    if (current.count == current.ranges.size()) std::abort();
    current.ranges[current.count++] = {reinterpret_cast<Address>(memory), bytes, true};
    current.bytes += bytes;
    current.peak = (std::max)(current.peak, current.count-current.freed);
    ++active;
    ReleaseSRWLockExclusive(&guard);
}

void release(void* memory) noexcept {
    if (memory && active.load()) {
        AcquireSRWLockExclusive(&guard);
        for (std::size_t i = 0; i < current.count; ++i) {
            auto& range = current.ranges[i];
            if (!range.live || range.first != reinterpret_cast<Address>(memory)) continue;
            range.live = false;
            current.released += range.size;
            ++current.freed;
            --active;
            break;
        }
        ReleaseSRWLockExclusive(&guard);
    }
    std::free(memory);
}

struct Pages {
    std::size_t count{}, committed{}, resident{}, total{}, totalResident{};
};

// Numeric page membership survives free only until the next bulk request.
// A reused address describes the page now, not who owns its new contents.
Pages measure(const Ledger& state, std::size_t pageSize) {
    static std::array<Address, 2048> targets;
    static std::array<PSAPI_WORKING_SET_EX_INFORMATION, 256> query;
    std::size_t used = 0;
    for (std::size_t i = 0; i < state.count; ++i) {
        const auto& block = state.ranges[i];
        for (auto p = block.first - block.first % pageSize; p < block.first+block.size; p += pageSize) {
            GW_CHECK(used < targets.size());
            targets[used++] = p;
        }
    }
    std::sort(targets.begin(), targets.begin()+used);
    const auto end = std::unique(targets.begin(), targets.begin()+used);
    Pages pages;
    pages.count = static_cast<std::size_t>(end-targets.begin());
    auto target = targets.begin();
    MEMORY_BASIC_INFORMATION region{};
    Address next = 0;
    while (::VirtualQuery(reinterpret_cast<void*>(next), &region, sizeof(region))) {
        auto first = reinterpret_cast<Address>(region.BaseAddress);
        GW_CHECK(first+region.RegionSize > next);
        next = first+region.RegionSize;
        if (region.State != MEM_COMMIT || region.Type != MEM_PRIVATE) continue;
        while (first < next) {
            const auto n = (std::min)(query.size(), (next-first)/pageSize);
            GW_CHECK(n);
            for (std::size_t j = 0; j < n; ++j) {
                query[j] = {};
                query[j].VirtualAddress = reinterpret_cast<void*>(first+j*pageSize);
            }
            GW_CHECK(::QueryWorkingSetEx(::GetCurrentProcess(), query.data(),
                                        static_cast<DWORD>(n*sizeof(query[0]))));
            for (std::size_t j = 0; j < n; ++j, first += pageSize) {
                const auto valid = query[j].VirtualAttributes.Valid;
                ++pages.total;
                pages.totalResident += valid;
                while (target != end && *target < first) ++target;
                if (target != end && *target == first) {
                    ++pages.committed;
                    pages.resident += valid;
                }
            }
        }
    }
    GW_CHECK(::GetLastError() == ERROR_INVALID_PARAMETER);
    return pages;
}
}  // namespace

// Only ordinary new/delete for the diagnostic executable. The payload
// strings under test use these forms. Missed allocations fail the ledger.
void* operator new(std::size_t size) {
    void* memory = std::malloc(size ? size : 1);
    if (!memory) throw std::bad_alloc();
    registerPayload(memory, size);
    return memory;
}

void operator delete(void* memory) noexcept { release(memory); }
void operator delete(void* memory, std::size_t) noexcept { release(memory); }

namespace gateway::probe {
void select(bool original) { segmentSize = original ? blockBytes : batchBytes; }
std::size_t segment() { return segmentSize; }

void beginBulk() {
    AcquireSRWLockExclusive(&guard);
    GW_CHECK(!active.load() && current.count == current.freed && current.bytes == current.released);
    current = {};
    ReleaseSRWLockExclusive(&guard);
}

void enterSend() { tracking = true; }
void leaveSend() { tracking = false; }

void sample(std::size_t ticket) {
    static Ledger snapshot;
    AcquireSRWLockShared(&guard);
    snapshot = current;
    ReleaseSRWLockShared(&guard);
    SYSTEM_INFO system{};
    ::GetSystemInfo(&system);
    const auto pages = measure(snapshot, system.dwPageSize);
    HEAP_SUMMARY heap{};
    heap.cb = sizeof(heap);
    GW_CHECK(::HeapSummary(::GetProcessHeap(), 0, &heap));
    GW_CHECK(std::fprintf(stderr,
        "ticket=%zu pid=%lu segment=%zu alloc=%zu freed=%zu bytes=%zu released=%zu peak=%zu "
        "pages=%zu committed=%zu resident=%zu private_pages=%zu private_resident=%zu "
        "heap=%zu heap_commit=%zu page_size=%lu\n",
        ticket, ::GetCurrentProcessId(), segmentSize, snapshot.count, snapshot.freed,
        snapshot.bytes, snapshot.released, snapshot.peak, pages.count, pages.committed,
        pages.resident, pages.total, pages.totalResident, heap.cbAllocated,
        heap.cbCommitted, system.dwPageSize) > 0);
    GW_CHECK(std::fflush(stderr) == 0);
}
}  // namespace gateway::probe
