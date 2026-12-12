// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

// Linux LP64 benchmark objects only. GNU ld wraps external calls from the
// executable and static archives, excluding inlined and shared-library calls.
#include "probe_report.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>

namespace {

constinit std::atomic<std::uint64_t> allocations{};
constinit std::atomic<std::uint64_t> copiedBytes{};
static_assert(decltype(allocations)::is_always_lock_free);

// The observer owns the read end and treats a missing report as unavailable.
// A single blocking write of the entire record fits within PIPE_BUF.
[[gnu::destructor]] void reportCounts() noexcept {
    const char* raw = std::getenv("GAMENET_HP0_COUNT_FD");
    if (!raw) return;
    int fd{};
    const char* end = raw + std::strlen(raw);
    const auto [next, error] = std::from_chars(raw, end, fd);
    if (error != std::errc{} || next != end || fd < 3) return;
    struct stat info{};
    const int flags = ::fcntl(fd, F_GETFL);
    if (flags < 0 || (flags & (O_ACCMODE | O_NONBLOCK)) != O_WRONLY ||
        ::fstat(fd, &info) != 0 || !S_ISFIFO(info.st_mode)) return;

    const hp0::ProbeReport report{
        hp0::kProbeMagic,
        allocations.load(std::memory_order_relaxed),
        copiedBytes.load(std::memory_order_relaxed),
    };
    while (::write(fd, &report, sizeof(report)) < 0 && errno == EINTR) {}
}

}  // namespace

// Count each requested length once, including overlapping memmove ranges.
// Only lock-free arithmetic runs beside the real calls.
extern "C" void* __real_memcpy(void*, const void*, std::size_t) noexcept;
extern "C" void* __real_memmove(void*, const void*, std::size_t) noexcept;

extern "C" void* __wrap_memcpy(void* dst, const void* src, std::size_t bytes) noexcept {
    void* result = __real_memcpy(dst, src, bytes);
    copiedBytes.fetch_add(bytes, std::memory_order_relaxed);
    return result;
}

extern "C" void* __wrap_memmove(void* dst, const void* src, std::size_t bytes) noexcept {
    void* result = __real_memmove(dst, src, bytes);
    copiedBytes.fetch_add(bytes, std::memory_order_relaxed);
    return result;
}

// Each real throwing call must return successfully before it can be counted.
// A failed nothrow request returns null and contributes nothing.
#define WRAP_NEW(symbol, signature, args)                                 \
    extern "C" void* __real_##symbol signature;                           \
    extern "C" void* __wrap_##symbol signature {                          \
        void* result = __real_##symbol args;                             \
        if (result) allocations.fetch_add(1, std::memory_order_relaxed); \
        return result;                                                   \
    }

WRAP_NEW(_Znwm, (std::size_t n), (n))
WRAP_NEW(_Znam, (std::size_t n), (n))
WRAP_NEW(_ZnwmRKSt9nothrow_t, (std::size_t n, const std::nothrow_t& t) noexcept, (n, t))
WRAP_NEW(_ZnamRKSt9nothrow_t, (std::size_t n, const std::nothrow_t& t) noexcept, (n, t))
WRAP_NEW(_ZnwmSt11align_val_t, (std::size_t n, std::align_val_t a), (n, a))
WRAP_NEW(_ZnamSt11align_val_t, (std::size_t n, std::align_val_t a), (n, a))
WRAP_NEW(_ZnwmSt11align_val_tRKSt9nothrow_t,
         (std::size_t n, std::align_val_t a, const std::nothrow_t& t) noexcept, (n, a, t))
WRAP_NEW(_ZnamSt11align_val_tRKSt9nothrow_t,
         (std::size_t n, std::align_val_t a, const std::nothrow_t& t) noexcept, (n, a, t))
#undef WRAP_NEW
