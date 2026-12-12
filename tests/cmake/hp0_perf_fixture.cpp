// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

// Linked only into the test double. Exercise the actual event setup, reads
// and serialization without requiring a host PMU.
#include <linux/perf_event.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string_view>

extern "C" FILE* __real_fopen(const char*, const char*);

extern "C" FILE* __wrap_fopen(const char* path, const char* mode) {
    const std::string_view name(path);
    if (!name.starts_with("/sys/kernel/")) return __real_fopen(path, mode);
    static char enter[] = "801\n";
    static char waking[] = "802\n";
    static char invalid[] = "802junk\n";
    if (name.ends_with("/events/raw_syscalls/sys_enter/id")) {
        if (std::getenv("HP0_TEST_TRACE_DENIED")) {
            errno = EACCES;
            return nullptr;
        }
        return ::fmemopen(enter, sizeof(enter) - 1, "r");
    }
    if (name.ends_with("/events/sched/sched_waking/id")) {
        if (name.starts_with("/sys/kernel/tracing/")) {
            errno = ENOENT;  // Exercise the alternate tracefs mount.
            return nullptr;
        }
        if (std::getenv("HP0_TEST_PERF_FAILURES")) return ::fmemopen(invalid, sizeof(invalid) - 1, "r");
        return ::fmemopen(waking, sizeof(waking) - 1, "r");
    }
    std::abort();
}

extern "C" long __wrap_syscall(long call, ...) {
    if (call != SYS_perf_event_open) std::abort();
    va_list args;
    va_start(args, call);
    const auto* event = va_arg(args, perf_event_attr*);
    const auto pid = va_arg(args, int);
    va_end(args);
    if (pid <= 0 || pid == ::getpid() || !event->disabled || !event->enable_on_exec ||
        !event->inherit || !event->exclude_hv ||
        event->exclude_kernel != (event->type != PERF_TYPE_TRACEPOINT) ||
        event->read_format != (PERF_FORMAT_TOTAL_TIME_ENABLED | PERF_FORMAT_TOTAL_TIME_RUNNING)) {
        std::abort();
    }
    std::uint64_t sample[3]{0, 100, 100};
    const bool fail = std::getenv("HP0_TEST_PERF_FAILURES") != nullptr;
    auto bytes = sizeof(sample);
    if (event->type == PERF_TYPE_TRACEPOINT) {
        if (event->config != 801 && event->config != 802) std::abort();
        if (fail) {
            errno = EACCES;
            return -1;
        }
        sample[0] = event->config == 801 ? 101 : 23;
    } else if (event->type == PERF_TYPE_HARDWARE && event->config == PERF_COUNT_HW_CPU_CYCLES) {
        if (fail) {
            errno = EACCES;
            return -1;
        }
        sample[0] = 12345678901;
    } else if (event->type == PERF_TYPE_HARDWARE && event->config == PERF_COUNT_HW_INSTRUCTIONS) {
        sample[2] = 99;
        if (fail) bytes = 8;
    } else if (event->type != PERF_TYPE_HW_CACHE ||
               event->config != (PERF_COUNT_HW_CACHE_LL | (PERF_COUNT_HW_CACHE_OP_READ << 8) |
                                 (PERF_COUNT_HW_CACHE_RESULT_MISS << 16))) {
        std::abort();
    } else if (fail) {
        sample[2] = 0;
    }
    int ends[2];
    if (::pipe(ends) || ::write(ends[1], sample, bytes) != static_cast<ssize_t>(bytes)) std::abort();
    ::close(ends[1]);
    return ends[0];
}
