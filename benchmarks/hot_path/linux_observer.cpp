// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

// The parent owns the perf events. Only the allocation and copy wrappers
// run inside the benchmark. No sampling thread touches the EventLoop.
#include "probe_report.h"

#include <linux/perf_event.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

namespace {

struct Cost {
    const char* key;
    std::uint64_t value{};
    std::string reason{};

    void error(const char* operation, int code) {
        reason = std::string(operation) + " failed (errno " + std::to_string(code) + ")";
    }
};

ssize_t readOnce(int fd, void* data, std::size_t size) {
    ssize_t result;
    do {
        result = ::read(fd, data, size);
    } while (result < 0 && errno == EINTR);
    return result;
}

struct Counter {
    Cost cost;
    std::uint32_t type;
    std::uint64_t config;
    int fd{-1};

    void attach(pid_t child) {
        perf_event_attr attr{};
        attr.size = sizeof(attr);
        attr.type = type;
        attr.config = config;
        attr.disabled = 1;
        attr.enable_on_exec = 1;
        attr.inherit = 1;
        // Kernel tracepoints would otherwise omit the events being counted.
        attr.exclude_kernel = type != PERF_TYPE_TRACEPOINT;
        attr.exclude_hv = 1;
        attr.read_format = PERF_FORMAT_TOTAL_TIME_ENABLED | PERF_FORMAT_TOTAL_TIME_RUNNING;
        fd = static_cast<int>(::syscall(SYS_perf_event_open, &attr, child, -1, -1, PERF_FLAG_FD_CLOEXEC));
        if (fd < 0) cost.error("perf_event_open", errno);
    }

    void finish() {
        if (fd < 0) return;
        struct {
            std::uint64_t value, enabled, running;
        } sample{};
        const auto bytes = readOnce(fd, &sample, sizeof(sample));
        if (bytes < 0) {
            cost.error("perf read", errno);
        } else if (bytes != sizeof(sample) || sample.running == 0) {
            cost.reason = "incomplete perf read or event never scheduled";
        } else if (sample.running != sample.enabled) {
            cost.reason = "event did not run for its entire enabled interval";
        } else {
            cost.value = sample.value;
        }
        ::close(fd);
    }
};

Counter tracepoint(const char* key, const char* event) {
    // IDs are kernel-specific. Only fall back for a missing mount or event.
    Counter counter{{key}, PERF_TYPE_TRACEPOINT, 0};
#ifdef GAMENET_HP0_HOSTED_TRACE_SNAPSHOT
    // One hosted diagnostic only. The workflow copies these two ID files
    // from this kernel before granting PERFMON to the observer alone.
    for (const char* mount : {"out/hp0/trace-ids/"}) {
#else
    for (const char* mount : {"/sys/kernel/tracing/events/", "/sys/kernel/debug/tracing/events/"}) {
#endif
        const auto path = std::string(mount) + event + "/id";
        auto* file = std::fopen(path.c_str(), "r");
        if (!file) {
            if (errno == ENOENT) continue;
            counter.cost.error("tracefs open", errno);
            return counter;
        }
        char buffer[32];
        auto length = std::fread(buffer, 1, sizeof(buffer), file);
        const bool complete = std::feof(file) && !std::ferror(file);
        std::fclose(file);
        if (length && buffer[length - 1] == '\n') --length;
        std::uint32_t id{};
        const auto [end, error] = std::from_chars(buffer, buffer + length, id);
        if (!complete || error != std::errc{} || end != buffer + length || !id) {
            counter.cost.reason = "invalid tracefs event ID";
        } else {
            counter.config = id;
        }
        return counter;
    }
    counter.cost.reason = "tracefs event ID not found";
    return counter;
}

std::array<Cost, 2> readProbe(int fd) {
    hp0::ProbeReport report{};
    // An unrelated child may have no probe, or have passed the pipe to a
    // descendant. Accept only a single complete report followed by EOF.
    char extra;
    const bool valid = ::fcntl(fd, F_SETFL, O_NONBLOCK) == 0 &&
        readOnce(fd, &report, sizeof(report)) == sizeof(report) &&
        report.magic == hp0::kProbeMagic && readOnce(fd, &extra, 1) == 0;
    ::close(fd);
    const auto* reason = valid ? "" : "missing or invalid HP0 allocation and copy report";
    return {Cost{"allocations", report.allocations, reason},
            Cost{"copied_bytes", report.copiedBytes, reason}};
}

bool publish(const char* path, const std::array<Cost, 7>& costs) {
    // All names and reason text are fixed ASCII plus decimal errno values.
    std::string json = R"({"schema":"gamenet.hot_path_observation.v1","costs":{)";
    for (const auto& cost : costs) {
        json += std::string("\"") + cost.key + "\":";
        json += cost.reason.empty() ? std::to_string(cost.value) : "null";
        json += ',';
    }
    json += R"("generic_posts":null,)"
            R"("handoffs":null,"latency_p50_us":null,"latency_p99_us":null,"latency_p999_us":null,)"
            R"("queue_age_max_us":null,"rss_bytes":null,"overload_recovery_ms":null,)"
            R"("shutdown_convergence_us":null},"unavailable":{)";
    bool first = true;
    for (const auto& cost : costs) {
        if (cost.reason.empty()) continue;
        if (!first) json += ',';
        first = false;
        json += std::string("\"") + cost.key + "\":\"" + cost.reason + "\"";
    }
    json += "}}\n";
    auto* output = std::fopen(path, "wx");
    if (!output) return false;
    const bool written = std::fwrite(json.data(), 1, json.size(), output) == json.size();
    if (std::fclose(output) == 0 && written) return true;
    ::unlink(path);
    return false;
}

}  // namespace

int main(int argc, char** argv) {
    // Keep synthetic perf readings out of the HP0 runner and its preflight.
#ifdef GAMENET_HP0_TEST_DOUBLE
    constexpr auto outputOption = "--fixture-cost-output";
#else
    constexpr auto outputOption = "--cost-output";
#endif
    if (argc < 5 || std::string_view(argv[1]) != outputOption ||
        std::string_view(argv[3]) != "--") {
        std::fprintf(stderr, "usage: observer %s FILE -- CHILD [ARGS...]\n", outputOption);
        return 2;
    }
    if (::access(argv[2], F_OK) == 0) {
        std::fputs("observer output already exists\n", stderr);
        return 2;
    }
    int gate[2], report[2];
    if (::pipe(gate) || ::pipe(report)) {
        std::perror("observer pipe");
        return 1;
    }
    const auto parent = ::getpid();
    const auto child = ::fork();
    if (child < 0) {
        std::perror("observer fork");
        return 1;
    }
    if (child == 0) {
        ::close(gate[1]);
        ::close(report[0]);
        // The ledger runner may time out and kill the observer.
        if (::prctl(PR_SET_PDEATHSIG, SIGKILL) < 0 || ::getppid() != parent ||
            ::setenv("GAMENET_HP0_COUNT_FD", std::to_string(report[1]).c_str(), 1) != 0) {
            ::_exit(126);
        }
        char byte;
        if (readOnce(gate[0], &byte, 1) != 0) ::_exit(126);
        ::close(gate[0]);
        ::execvp(argv[4], argv + 4);
        std::perror("observer exec");
        ::_exit(127);
    }

    ::close(gate[0]);
    ::close(report[1]);
    // Each event is independent of availability and scheduling of the rest.
    Counter events[]{
        {{"cycles"}, PERF_TYPE_HARDWARE, PERF_COUNT_HW_CPU_CYCLES},
        {{"instructions"}, PERF_TYPE_HARDWARE, PERF_COUNT_HW_INSTRUCTIONS},
        {{"llc_load_misses"}, PERF_TYPE_HW_CACHE, PERF_COUNT_HW_CACHE_LL |
            (PERF_COUNT_HW_CACHE_OP_READ << 8) | (PERF_COUNT_HW_CACHE_RESULT_MISS << 16)},
        tracepoint("syscalls", "raw_syscalls/sys_enter"),
        tracepoint("wakeups", "sched/sched_waking"),
    };
    for (auto& event : events) {
        if (event.cost.reason.empty()) event.attach(child);
    }
    ::close(gate[1]);  // EOF releases the child only after all attach attempts.
    int status{};
    while (::waitpid(child, &status, 0) < 0) {
        if (errno == EINTR) continue;
        std::perror("observer waitpid");
        return 1;
    }
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    if (!WIFEXITED(status)) return 1;
    if (WEXITSTATUS(status) != 0) return WEXITSTATUS(status);

    for (auto& event : events) event.finish();
    const auto [allocations, copies] = readProbe(report[0]);
    if (!publish(argv[2], {events[0].cost, events[1].cost, events[2].cost,
                           allocations, copies, events[3].cost, events[4].cost})) {
        std::perror("observer output");
        return 1;
    }
    return 0;
}
