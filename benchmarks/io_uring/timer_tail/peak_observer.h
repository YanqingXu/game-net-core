// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "gamenet/core/net/EventLoop.h"
#include "gamenet/core/net/TcpServer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>

namespace gamenet::bench {

class PeakObservation {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;
    static constexpr auto tickPeriod = std::chrono::milliseconds(1);
    static constexpr std::size_t workerCount = 2;

    PeakObservation() {
        const char* selected = std::getenv("GAMENET_PEAK_CASE");
        if (!selected) {
            return;
        }
        scenario_ = selected;
        if (scenario_ != "control" && scenario_ != "saturated" &&
            scenario_ != "paced") {
            throw std::invalid_argument("invalid peak scenario");
        }
        const auto duration = parseInt(requiredEnv("GAMENET_PEAK_WINDOW_MS"));
        if (duration < 250 || duration > 20000) {
            throw std::invalid_argument("invalid bounded peak window");
        }
        window_ = std::chrono::milliseconds(duration);
        output_ = requiredEnv("GAMENET_PEAK_OUTPUT");

        std::string_view placements = requiredEnv("GAMENET_PEAK_CPUS");
        for (std::size_t i = 0; i < cpus_.size(); ++i) {
            const auto comma = placements.find(',');
            if ((comma == std::string_view::npos) != (i + 1 == cpus_.size())) {
                throw std::invalid_argument("peak profile requires four CPU IDs");
            }
            cpus_[i] = parseInt(placements.substr(0, comma));
            if (cpus_[i] < 0 || cpus_[i] >= CPU_SETSIZE) {
                throw std::invalid_argument("CPU ID outside affinity mask");
            }
            if (comma != std::string_view::npos) {
                placements.remove_prefix(comma + 1);
            }
        }
        auto sorted = cpus_;
        std::sort(sorted.begin(), sorted.end());
        if (std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end()) {
            throw std::invalid_argument("peak CPU IDs must be distinct");
        }
        for (auto& owner : owners_) {
            owner.ticks.reserve(static_cast<std::size_t>(duration));
        }
    }

    bool active() const noexcept { return !scenario_.empty(); }
    bool paced() const noexcept { return scenario_ == "paced"; }
    auto window() const noexcept { return window_; }

    void bindWorkers(net::TcpServer& server) {
        server.setThreadInitCallback([this](net::EventLoop* loop) {
            const auto index = nextOwner_.fetch_add(1);
            auto& owner = owners_.at(index);
            pin(cpus_[index]);
            owner.loop = loop;
            owner.executor = loop->executor();
            owner.tid = ::gettid();
            if (::pthread_getcpuclockid(::pthread_self(), &owner.clock) != 0) {
                throw std::runtime_error("owner CPU clock unavailable");
            }
        });
    }

    void pinCoordinator() const {
        if (nextOwner_.load() != workerCount) {
            throw std::runtime_error("peak worker count mismatch");
        }
        cpu_set_t mask;
        CPU_ZERO(&mask);
        for (std::size_t group = 0; group < workerCount; ++group) {
            CPU_SET(cpus_[workerCount + group], &mask);
        }
        applyAffinity(mask);
    }

    void pinPeer(std::size_t group) const {
        pin(cpus_.at(workerCount + group));
    }

    void arm(TimePoint begin, TimePoint end) {
        begin_ = begin;
        end_ = end;
        if (scenario_ == "control") {
            return;
        }
        for (auto& owner : owners_) {
            if (!owner.executor.tryQueue([&owner, begin, end] {
                    owner.schedule(begin + tickPeriod, end);
                })) {
                throw std::runtime_error("owner timer setup was rejected");
            }
        }
    }

    void measureOwnerCpu() {
        std::this_thread::sleep_until(begin_);
        cpuBegin_ = Clock::now();
        for (auto& owner : owners_) {
            owner.cpuStart = cpuNow(owner.clock);
        }
        cpuBeginReadEnd_ = Clock::now();
        std::this_thread::sleep_until(end_);
        cpuEnd_ = Clock::now();
        for (auto& owner : owners_) {
            owner.cpuEnd = cpuNow(owner.clock);
        }
        cpuEndReadEnd_ = Clock::now();
    }

    void waitForTimers() {
        if (scenario_ == "control") {
            return;
        }
        for (auto& owner : owners_) {
            auto done = owner.finished.get_future();
            if (done.wait_for(std::chrono::seconds(2)) != std::future_status::ready) {
                throw std::runtime_error("owner timer failed to retire");
            }
            done.get();
        }
    }

    void recordLoad(const std::array<std::uint64_t, workerCount>& scored,
                    const std::array<std::uint64_t, workerCount>& warmed,
                    std::size_t connections, std::size_t payload) {
        scored_ = scored;
        warmed_ = warmed;
        connections_ = connections;
        payload_ = payload;
    }

    void write(const std::vector<std::uint64_t>& accepts,
               std::size_t connected, std::size_t disconnected) const {
        std::ofstream metrics(output_ / "peak.csv");
        std::ofstream ticks(output_ / "timer.csv");
        metrics.exceptions(std::ios::badbit | std::ios::failbit);
        ticks.exceptions(std::ios::badbit | std::ios::failbit);
        metrics << "key,value\ncase," << scenario_ << "\nconnections," << connections_
                << "\npayload_bytes," << payload_
                << "\nwindow_begin_ns," << ns(begin_) << "\nwindow_end_ns," << ns(end_)
                << "\nowner_cpu_begin_ns," << ns(cpuBegin_)
                << "\nowner_cpu_begin_read_end_ns," << ns(cpuBeginReadEnd_)
                << "\nowner_cpu_end_ns," << ns(cpuEnd_)
                << "\nowner_cpu_end_read_end_ns," << ns(cpuEndReadEnd_)
                << "\naccept_count_groups," << accepts.size()
                << "\nconnected," << connected
                << "\ndisconnected," << disconnected << '\n';
        ticks << "worker,deadline_ns,callback_ns\n";
        for (std::size_t i = 0; i < workerCount; ++i) {
            const auto& owner = owners_[i];
            metrics << "worker_cpu_" << i << ',' << cpus_[i]
                    << "\npeer_cpu_" << i << ',' << cpus_[workerCount + i]
                    << "\nworker_tid_" << i << ',' << owner.tid
                    << "\nworker_cpu_start_" << i << ',' << owner.cpuStart
                    << "\nworker_cpu_end_" << i << ',' << owner.cpuEnd
                    << "\nworker_accepts_" << i << ',' << accepts.at(i)
                    << "\nscored_echoes_" << i << ',' << scored_[i]
                    << "\nwarmup_echoes_" << i << ',' << warmed_[i] << '\n';
            for (const auto& row : owner.ticks) {
                ticks << i << ',' << ns(row.first) << ',' << ns(row.second) << '\n';
            }
        }
        metrics.close();
        ticks.close();
    }

private:
    struct Owner {
        net::EventLoop* loop{};
        net::EventLoopExecutor executor;
        clockid_t clock{};
        pid_t tid{};
        std::uint64_t cpuStart{};
        std::uint64_t cpuEnd{};
        std::promise<void> finished;
        std::vector<std::pair<TimePoint, TimePoint>> ticks;

        void schedule(TimePoint deadline, TimePoint end) {
            loop->assertInLoopThread();
            if (deadline >= end) {
                finished.set_value();
                return;
            }
            if (!loop->runAt(deadline, [this, deadline, end] {
                    const auto fired = Clock::now();
                    if (fired < deadline) {
                        finished.set_exception(std::make_exception_ptr(
                            std::runtime_error("peak timer fired early")));
                        return;
                    }
                    ticks.emplace_back(deadline, fired);
                    schedule(deadline + (1 + (fired - deadline) / tickPeriod) * tickPeriod,
                        end);
                }).valid()) {
                finished.set_exception(std::make_exception_ptr(
                    std::runtime_error("peak timer admission failed")));
            }
        }
    };

    static const char* requiredEnv(const char* key) {
        const char* value = std::getenv(key);
        if (!value || !*value) {
            throw std::invalid_argument(key);
        }
        return value;
    }

    static int parseInt(std::string_view text) {
        int value{};
        const auto* end = text.data() + text.size();
        const auto result = std::from_chars(text.data(), end, value);
        if (result.ec != std::errc{} || result.ptr != end) {
            throw std::invalid_argument("invalid peak profile integer");
        }
        return value;
    }

    static void applyAffinity(const cpu_set_t& mask) {
        if (::sched_setaffinity(0, sizeof(mask), &mask) != 0) {
            throw std::runtime_error("peak CPU affinity failed");
        }
    }

    static void pin(int cpu) {
        cpu_set_t mask;
        CPU_ZERO(&mask);
        CPU_SET(cpu, &mask);
        applyAffinity(mask);
    }

    static std::int64_t ns(TimePoint time) {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
            time.time_since_epoch()).count();
    }

    static std::uint64_t cpuNow(clockid_t clock) {
        timespec value{};
        if (::clock_gettime(clock, &value) != 0) {
            throw std::runtime_error("peak CPU sampling failed");
        }
        return static_cast<std::uint64_t>(value.tv_sec) * 1000000000ULL +
            static_cast<std::uint64_t>(value.tv_nsec);
    }

    std::string_view scenario_;
    std::chrono::milliseconds window_{};
    std::filesystem::path output_;
    std::array<int, workerCount * 2> cpus_{};
    std::array<Owner, workerCount> owners_{};
    std::atomic<std::size_t> nextOwner_{};
    TimePoint begin_{}, end_{};
    TimePoint cpuBegin_{}, cpuBeginReadEnd_{}, cpuEnd_{}, cpuEndReadEnd_{};
    std::array<std::uint64_t, workerCount> scored_{}, warmed_{};
    std::size_t connections_{}, payload_{};
};

}  // namespace gamenet::bench
