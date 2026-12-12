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
#include <cstdlib>

extern "C" long __wrap_syscall(long call, ...) {
    if (call != SYS_perf_event_open) std::abort();
    va_list args;
    va_start(args, call);
    const auto* event = va_arg(args, perf_event_attr*);
    const auto pid = va_arg(args, int);
    va_end(args);
    if (pid <= 0 || pid == ::getpid() || !event->disabled || !event->enable_on_exec ||
        !event->inherit || !event->exclude_kernel || !event->exclude_hv ||
        event->read_format != (PERF_FORMAT_TOTAL_TIME_ENABLED | PERF_FORMAT_TOTAL_TIME_RUNNING)) {
        std::abort();
    }
    std::uint64_t sample[3]{0, 100, 100};
    const bool fail = std::getenv("HP0_TEST_PERF_FAILURES") != nullptr;
    auto bytes = sizeof(sample);
    if (event->type == PERF_TYPE_HARDWARE && event->config == PERF_COUNT_HW_CPU_CYCLES) {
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
