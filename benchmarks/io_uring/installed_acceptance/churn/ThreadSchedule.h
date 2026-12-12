// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <fcntl.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace churn {

struct Counters {
    std::int64_t cpu;
    unsigned long long wait;
    unsigned long long slices;
};

// Open on the measured thread. The peer only reads kernel counters, never
// the owner's EventLoop or Hub. The owner outlives the joined peer.
class ThreadMeter {
public:
    ThreadMeter() {
        if (::pthread_getcpuclockid(::pthread_self(), &clock_) != 0) {
            throw std::runtime_error("thread CPU clock unavailable");
        }
        fd_ = ::open("/proc/thread-self/schedstat", O_RDONLY | O_CLOEXEC);
        if (fd_ < 0) throw std::runtime_error("thread schedstat unavailable");
    }
    ThreadMeter(const ThreadMeter&) = delete;
    ThreadMeter& operator=(const ThreadMeter&) = delete;
    ~ThreadMeter() { ::close(fd_); }

    Counters read() const {
        timespec cpu{};
        if (::clock_gettime(clock_, &cpu) != 0) {
            throw std::runtime_error("cannot read thread CPU clock");
        }
        char line[128]{};
        ssize_t size;
        do {
            size = ::pread(fd_, line, sizeof(line) - 1, 0);
        } while (size < 0 && errno == EINTR);
        Counters value{cpu.tv_sec * 1'000'000'000LL + cpu.tv_nsec, 0, 0};
        unsigned long long runtime{};
        if (size <= 0 || line[size - 1] != '\n' ||
            std::sscanf(line, "%llu %llu %llu", &runtime, &value.wait, &value.slices) != 3) {
            throw std::runtime_error("invalid thread schedstat");
        }
        return value;
    }

private:
    clockid_t clock_{};
    int fd_{-1};
};

class Trace {
public:
    bool split() const { return split_; }
    void reserve(std::size_t rounds) { rows_.reserve(rounds * (split_ ? 3 : 2)); }
    void capture(const ThreadMeter& owner, const ThreadMeter& peer) {
        const auto start = now();
        const auto first = owner.read();
        const auto second = peer.read();
        rows_.push_back({start, now(), first, second});
    }

    void write() const {
        std::ofstream out;
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out.open("schedule.csv");
        out << "begin_ns,end_ns,owner_cpu_ns,owner_wait_ns,owner_slices,"
               "peer_cpu_ns,peer_wait_ns,peer_slices\n";
        for (const auto& [begin, end, owner, peer] : rows_) {
            out << begin << ',' << end << ',' << owner.cpu << ',' << owner.wait << ','
                << owner.slices << ',' << peer.cpu << ',' << peer.wait << ','
                << peer.slices << '\n';
        }
        out.close();
    }

private:
    static std::int64_t now() {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    struct Snapshot {
        std::int64_t begin, end;
        Counters owner, peer;
    };
    bool split_ = std::getenv("GAMENET_SPLIT_ROUND") != nullptr;
    std::vector<Snapshot> rows_;
};

}  // namespace churn
