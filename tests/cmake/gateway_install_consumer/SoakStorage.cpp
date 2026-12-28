// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

// Optional Windows application allocation policy. Linked into the installed
// consumer only. The server and the eight residents precede activation.
#include "Scenario.h"

#include <new>
#include <windows.h>

namespace {
struct Lock {
    Lock() { ::AcquireSRWLockExclusive(&mutex); }
    ~Lock() { ::ReleaseSRWLockExclusive(&mutex); }
    static inline constinit SRWLOCK mutex = SRWLOCK_INIT;
};

template<std::size_t Size>
struct Slab {
    static_assert(Size % __STDCPP_DEFAULT_NEW_ALIGNMENT__ == 0);
    static constexpr std::size_t count = 192;
    std::byte* base{};
    std::size_t live{}, peak{}, bytes{};
    std::array<std::size_t, count> requested{};
    std::array<std::size_t, count> slots{};

    void start() {
        GW_CHECK(!base && !live);
        base = static_cast<std::byte*>(std::malloc(Size * count));
        GW_CHECK(base);
        for (std::size_t i = 0; i < count; ++i) slots[i] = i;
    }
    void* allocate(std::size_t size) {
        GW_CHECK(live < count);
        const auto index = slots[live++];
        if (live > peak) peak = live;
        GW_CHECK(!requested[index]);
        requested[index] = size;
        bytes += size;
        return base + Size * index;
    }
    bool release(void* ptr) {
        const auto offset = reinterpret_cast<std::uintptr_t>(ptr) - reinterpret_cast<std::uintptr_t>(base);
        if (offset >= Size * count) return false;
        const auto index = offset / Size;
        GW_CHECK(offset % Size == 0 && live && requested[index]);
        bytes -= requested[index];
        requested[index] = 0;
        slots[--live] = index;
        return true;
    }
    void stop() {
        GW_CHECK(base && peak && !live && !bytes);
        std::free(base);
        base = nullptr;
    }
};

constinit Slab<512> small;
constinit Slab<2048> medium;
constinit bool accepting{};
}  // namespace

void* operator new(std::size_t size) {
    if (size >= 192 && size <= 2048) {
        Lock lock;
        if (accepting) {
            return size <= 512 ? small.allocate(size) : medium.allocate(size);
        }
    }
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}

void operator delete(void* p) noexcept {
    if (!p) return;
    {
        Lock lock;
        if (small.base && (small.release(p) || medium.release(p))) return;
    }
    std::free(p);
}
void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }

namespace gateway::storage {
void start() {
    Lock lock;
    small.start();
    medium.start();
}
// Select allocations only during the join burst. Persistent queue growth
// during game commands and transient sampling tasks stay on the CRT heap.
// Returns remain valid across all phases, including worker shutdown.
void admitting(bool active) {
    Lock lock;
    GW_CHECK(small.base && accepting != active);
    accepting = active;
}
void snapshot(char* record, std::size_t capacity) {
    Lock lock;
    GW_CHECK(!accepting);
    if (!small.base) return;
    const auto n = std::snprintf(record, capacity, " storage=%zu/%zu/%zu/%zu/%zu/%zu",
                                 small.live, medium.live, small.bytes, medium.bytes, small.peak, medium.peak);
    GW_CHECK(n > 0 && static_cast<std::size_t>(n) < capacity);
}
void stop() {
    Lock lock;
    GW_CHECK(!accepting);
    small.stop();
    medium.stop();
}
}  // namespace gateway::storage
