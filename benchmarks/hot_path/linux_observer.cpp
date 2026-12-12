// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

// The parent observes one child from exec through exit. Only the allocation
// probe runs inside the benchmark. No sampling thread touches the EventLoop.
#include <linux/perf_event.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

#include <array>
#include <cerrno>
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
        attr.exclude_kernel = 1;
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

Cost readAllocations(int fd) {
    Cost cost{"allocations"};
    // An unrelated child may have no probe, or have passed the pipe to a
    // descendant. Accept only a single complete report followed by EOF.
    char extra;
    if (::fcntl(fd, F_SETFL, O_NONBLOCK) < 0 ||
        readOnce(fd, &cost.value, sizeof(cost.value)) != sizeof(cost.value) ||
        readOnce(fd, &extra, 1) != 0) {
        cost.reason = "missing or invalid HP0 allocation report";
    }
    ::close(fd);
    return cost;
}

bool publish(const char* path, const std::array<Cost, 4>& costs) {
    // All names and reason text are fixed ASCII plus decimal errno values.
    std::string json = R"({"schema":"gamenet.hot_path_observation.v1","costs":{)";
    for (const auto& cost : costs) {
        json += std::string("\"") + cost.key + "\":";
        json += cost.reason.empty() ? std::to_string(cost.value) : "null";
        json += ',';
    }
    json += R"("copied_bytes":null,"syscalls":null,"wakeups":null,"generic_posts":null,)"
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
    if (argc < 5 || std::string_view(argv[1]) != "--cost-output" ||
        std::string_view(argv[3]) != "--") {
        std::fputs("usage: observer --cost-output FILE -- CHILD [ARGS...]\n", stderr);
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
    // Separate events let one unsupported PMU event fail independently.
    Counter events[]{
        {{"cycles"}, PERF_TYPE_HARDWARE, PERF_COUNT_HW_CPU_CYCLES},
        {{"instructions"}, PERF_TYPE_HARDWARE, PERF_COUNT_HW_INSTRUCTIONS},
        {{"llc_load_misses"}, PERF_TYPE_HW_CACHE, PERF_COUNT_HW_CACHE_LL |
            (PERF_COUNT_HW_CACHE_OP_READ << 8) | (PERF_COUNT_HW_CACHE_RESULT_MISS << 16)},
    };
    for (auto& event : events) event.attach(child);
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
    if (!publish(argv[2], {events[0].cost, events[1].cost, events[2].cost, readAllocations(report[0])})) {
        std::perror("observer output");
        return 1;
    }
    return 0;
}
