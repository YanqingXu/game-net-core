// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "Scenario.h"

#include <atomic>
#include <cstdlib>
#include <new>
#ifdef _WIN32
#include <process.h>
#else
#include <malloc.h>
#include <unistd.h>
#endif

// No payloads, addresses or thread handles are exported. Track large
// ordinary C++ allocations separately from allocator-wide counters.
namespace {
struct Record {
    void* pointer{};
    std::size_t bytes{};
};
constinit std::array<Record, 64> blocks{};
constinit std::atomic_flag busy{};
constinit std::size_t allocated{}, freed{}, requested{}, returned{}, peak{};
struct Lock {
    Lock() { while (busy.test_and_set(std::memory_order_acquire)) {} }
    ~Lock() { busy.clear(std::memory_order_release); }
};
}  // namespace

void observeRequest(void* memory, std::size_t size) {
    if (size < 256 * 1024) return;
    Lock guard;
    for (auto& item : blocks) {
        if (item.pointer) continue;
        item = {memory, size};
        ++allocated;
        requested += size;
        peak = (std::max)(peak, requested - returned);
        return;
    }
    GW_CHECK(false);
}

void observeReturn(void* memory) {
    if (!memory) return;
    Lock guard;
    for (auto& item : blocks) {
        if (memory != item.pointer) continue;
        ++freed;
        returned += item.bytes;
        item = {};
        return;
    }
}

#ifndef GATEWAY_RECOVERY_STORAGE
void* operator new(std::size_t size) {
    auto* memory = std::malloc(size ? size : 1);
    if (!memory) throw std::bad_alloc();
    observeRequest(memory, size);
    return memory;
}
void operator delete(void* memory) noexcept {
    observeReturn(memory);
    std::free(memory);
}
void operator delete(void* memory, std::size_t) noexcept { ::operator delete(memory); }
#endif

void gateway::recoverySample(unsigned ticket) {
    std::size_t calls, bytes, releases, total, high;
    {
        Lock guard;
        calls = allocated;
        bytes = requested;
        releases = freed;
        total = returned;
        high = peak;
        GW_CHECK(calls == releases && bytes == total);
        allocated = requested = freed = returned = peak = 0;
    }
#ifdef _WIN32
    const int pid = ::_getpid();
#else
    const int pid = ::getpid();
#endif
    std::printf("probe ticket=%u pid=%d alloc=%zu/%zu freed=%zu/%zu peak=%zu\n",
                ticket, pid, calls, bytes, releases, total, high);
#ifdef _WIN32
    inspectPages(ticket);
#else
    const auto info = ::mallinfo2();
    std::printf("arena ticket=%u size=%zu used=%zu free=%zu mapped=%zu regions=%zu\n",
                ticket, info.arena, info.uordblks, info.fordblks, info.hblkhd, info.hblks);
#endif
}
