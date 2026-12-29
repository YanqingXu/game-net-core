// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

// Linked only into the opt-in installed consumer. Temporary owners use
// ordinary new, including calls from the statically linked library.
#include "Scenario.h"

#include <atomic>
#include <bit>
#include <cstdlib>
#include <new>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#ifdef GATEWAY_RSS_PROBE
#include <sys/prctl.h>
#endif
#endif

#ifdef GATEWAY_RECOVERY_PROBE
void observeRequest(void*, std::size_t);
void observeReturn(void*);
#endif

namespace {
constexpr std::size_t limit = 64 * 1024 * 1024;
constexpr std::size_t minimum = 64 * 1024;
struct Totals {
    std::size_t calls{}, returns{}, bytes{}, freed{}, peak{}, mappings{}, mapped{}, released{};
};

struct alignas(__STDCPP_DEFAULT_NEW_ALIGNMENT__) Header {
    std::byte* next;
    std::size_t size;
};

struct Region {
    std::byte* base;
    std::size_t bytes;
};

struct Bin {
    std::byte* returned{};
    std::byte* cursor{};
    std::size_t remaining{};
};

struct Stage {
    bool open{};
    std::array<Region, 128> regions{};
    std::array<Bin, 25> bins{};
    Totals totals{};

    // Add room for common wire headers and string terminators without
    // doubling the class for a payload just over a power of two.
    static unsigned index(std::size_t n) {
        GW_CHECK(n && n <= (1U << 24));
        return n <= 64 ? 0 : static_cast<unsigned>(std::bit_width(n - 65));
    }

    std::byte* acquire(std::size_t length) {
        GW_CHECK(totals.mappings < regions.size() && length <= limit - totals.mapped);
#ifdef _WIN32
        auto* p = ::VirtualAlloc(nullptr, length, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        GW_CHECK(p);
#else
        auto* p = ::mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        GW_CHECK(p != MAP_FAILED);
#ifdef GATEWAY_RSS_PROBE
        GW_CHECK(::prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, p, length, "cr63-stage") == 0);
#endif
#endif
        auto* data = ::new(p) std::byte[length];
        regions[totals.mappings++] = {data, length};
        totals.mapped += length;
        return data;
    }

    void* allocate(std::size_t n) {
        const auto order = index(n);
        auto& bin = bins[order];
        auto* slot = bin.returned;
        if (slot) {
            bin.returned = std::launder(reinterpret_cast<Header*>(slot))->next;
        } else {
            constexpr auto alignment = alignof(Header);
            const auto bytes = 64 + (std::size_t{1} << order) + sizeof(Header);
            const auto stride = (bytes + alignment - 1) & ~(alignment - 1);
            if (bin.remaining < stride) {
                bin.remaining = (stride + minimum - 1) / minimum * minimum;
                bin.cursor = acquire(bin.remaining);
            }
            slot = bin.cursor;
            bin.cursor += stride;
            bin.remaining -= stride;
        }
        ::new(slot) Header{nullptr, n};
        ++totals.calls;
        totals.bytes += n;
        totals.peak = (std::max)(totals.peak, totals.bytes - totals.freed);
        return slot + sizeof(Header);
    }

    bool release(void* p) {
        const auto addr = reinterpret_cast<std::uintptr_t>(p);
        for (std::size_t i = 0; i < totals.mappings; ++i) {
            const auto offset = addr - reinterpret_cast<std::uintptr_t>(regions[i].base);
            if (offset >= regions[i].bytes) continue;
            GW_CHECK(offset >= sizeof(Header) && offset % alignof(Header) == 0);
            auto* slot = regions[i].base + (offset - sizeof(Header));
            auto* block = std::launder(reinterpret_cast<Header*>(slot));
            auto& bin = bins[index(block->size)];
            ++totals.returns;
            totals.freed += block->size;
            block->size = 0;
            block->next = bin.returned;
            bin.returned = slot;
            return true;
        }
        return false;
    }
};

constinit Stage stage;
constinit Totals settled;
thread_local bool resident{};
constinit unsigned residents{};
constinit std::atomic_flag busy{};
struct Lock {
    Lock() { while (busy.test_and_set(std::memory_order_acquire)) {} }
    ~Lock() { busy.clear(std::memory_order_release); }
};
}  // namespace

void* operator new(std::size_t size) {
    void* p{};
    {
        Lock lock;
        if (stage.open && !resident) p = stage.allocate(size ? size : 1);
    }
    if (!p) p = std::malloc(size ? size : 1);
    if (!p) throw std::bad_alloc();
#ifdef GATEWAY_RECOVERY_PROBE
    observeRequest(p, size);
#endif
    return p;
}

void operator delete(void* p) noexcept {
    if (!p) return;
#ifdef GATEWAY_RECOVERY_PROBE
    observeReturn(p);
#endif
    {
        Lock lock;
        if (stage.open && stage.release(p)) return;
    }
    std::free(p);
}
void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { ::operator delete(p); }

namespace gateway::recovery_storage {
#if defined(_WIN32) && defined(GATEWAY_RECOVERY_PROBE)
static std::array<DWORD, 5> owners{};

void reportOwners() {
    std::array<DWORD, 5> ids;
    {
        Lock lock;
        GW_CHECK(residents == owners.size());
        ids = owners;
    }
    std::printf("cr62 owners=%lu", ::GetCurrentThreadId());
    for (auto id : ids) std::printf("/%lu", id);
    std::printf("\n");
}
#endif

void markResident() {
    // A repeating timer can renew its node during any temporary fixture.
    // Its lifetime belongs to the persistent loop, not the current stage.
    Lock lock;
    GW_CHECK(!stage.open && !resident && residents < 5);
#if defined(_WIN32) && defined(GATEWAY_RECOVERY_PROBE)
    owners[residents] = ::GetCurrentThreadId();
#endif
    resident = true;
    ++residents;
}

void begin() {
    Lock lock;
    GW_CHECK(!stage.open && !stage.totals.calls && !settled.calls && !resident && residents == 5);
    stage.open = true;
}

void finish() {
    Lock lock;
    const auto& s = stage.totals;
    if (s.calls != s.returns || s.bytes != s.freed) {
        std::fprintf(stderr, "outstanding allocations=%zu bytes=%zu\n", s.calls-s.returns, s.bytes-s.freed);
    }
    GW_CHECK(stage.open && s.calls && s.calls == s.returns && s.bytes == s.freed);
    settled = s;
    for (std::size_t i = 0; i < s.mappings; ++i) {
        const auto& region = stage.regions[i];
#ifdef _WIN32
        GW_CHECK(::VirtualFree(region.base, 0, MEM_RELEASE));
#else
        GW_CHECK(::munmap(region.base, region.bytes) == 0);
#endif
        settled.released += region.bytes;
    }
    GW_CHECK(s.mapped == settled.released);
    stage = {};
}

void sample(char* out, std::size_t size) {
    // Only the coordinator touches settled, between finish and begin.
    GW_CHECK(!stage.open);
    const auto& s = settled;
    const auto n = std::snprintf(out, size, " store=%zu/%zu/%zu/%zu/%zu/%zu/%zu/%zu",
                                 s.calls, s.returns, s.bytes, s.freed, s.peak, s.mappings, s.mapped, s.released);
    GW_CHECK(n > 0 && static_cast<std::size_t>(n) < size);
    settled = {};
}
}  // namespace gateway::recovery_storage
