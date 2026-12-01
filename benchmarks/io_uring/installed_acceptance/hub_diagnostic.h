// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0
#pragma once

// Diagnostic overlay only. No installed/public contract uses this header.
#ifndef GAMENET_HUB_DIAGNOSTIC
#define GAMENET_HUB_DIAGNOSTIC 0
#endif

#include <array>
#include <atomic>
#include <cstdint>
#include <ostream>
#include <time.h>

namespace gamenet_hub_diagnostic {
inline constexpr bool enabled = GAMENET_HUB_DIAGNOSTIC != 0;
inline constexpr std::size_t waves = 4;
inline constexpr std::size_t closesPerWave = 64;
inline constexpr std::size_t eventCapacity = 16384;
inline constexpr std::size_t monitorCapacity = 32768;

inline std::int64_t now() noexcept {
    timespec value{};
    ::clock_gettime(CLOCK_MONOTONIC, &value);
    return value.tv_sec * INT64_C(1000000000) + value.tv_nsec;
}
inline std::int64_t cpuNow() noexcept {
    timespec value{};
    ::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &value);
    return value.tv_sec * INT64_C(1000000000) + value.tv_nsec;
}
struct Interval { std::int64_t begin{}, end{}; };
struct PeerWave {
    std::int64_t begin{}, end{}, cpuBegin{}, cpuEnd{}, retired{};
    std::array<Interval, closesPerWave> closes{};
};
struct Counts {
    std::uint64_t attempts{}, scans{}, passes{}, visits{}, zeroClosingVisits{};
};
enum class Kind : std::uint8_t {
    Terminal, Eof, Closing, ScanBegin, ScanEnd, Finalize, Callback, ObservedClose
};
inline constexpr const char* names[] = {
    "terminal", "eof", "closing", "scan_begin", "scan_end", "finalize",
    "callback", "observed_close"
};
struct Event {
    std::int64_t ns{};
    Kind kind{};
    std::uint32_t wave{}, slot{}, generation{}, detail{};
    std::uint64_t closing{};
    Counts counts{};
};
struct Owner {
    std::uint64_t shadowClosing{}, invalidTransitions{};
    std::array<Counts, waves> counts{};
    std::array<Event, eventCapacity> events{};
    std::size_t eventCount{}, eventOverflow{};
    std::array<Interval, monitorCapacity> monitors{};
    std::size_t monitorCount{}, monitorOverflow{};
    Counts* scanCounts{};
};
// Peer writes only peer-owned records and this bounded phase marker. Owner
// records are never observed by the peer; serialization happens after join.
inline std::atomic<unsigned> activeWave{0};
inline std::array<PeerWave, waves> peers{};
inline thread_local Owner owner{};

inline void event(Kind kind, std::uint32_t slot = 0,
                  std::uint32_t generation = 0, std::uint32_t detail = 0,
                  unsigned forcedWave = 0) noexcept {
    if constexpr (!enabled) return;
    const auto wave = forcedWave ? forcedWave : activeWave.load(std::memory_order_acquire);
    if (wave == 0 || wave > waves) return;
    if (owner.eventCount == eventCapacity) { ++owner.eventOverflow; return; }
    owner.events[owner.eventCount++] = {
        now(), kind, wave, slot, generation, detail, owner.shadowClosing,
        owner.counts[wave - 1]
    };
}
inline void firstClosing(std::uint32_t slot, std::uint32_t generation) noexcept {
    if constexpr (!enabled) return;
    ++owner.shadowClosing;
    event(Kind::Closing, slot, generation);
}
inline void finalize(std::uint32_t slot, std::uint32_t generation) noexcept {
    if constexpr (!enabled) return;
    if (owner.shadowClosing == 0) ++owner.invalidTransitions;
    else --owner.shadowClosing;
    event(Kind::Finalize, slot, generation);
}
inline void attempt() noexcept {
    if constexpr (!enabled) return;
    const auto wave = activeWave.load(std::memory_order_acquire);
    if (wave && wave <= waves) ++owner.counts[wave - 1].attempts;
}
struct Scan {
    unsigned wave{};
    explicit Scan() noexcept {
        if constexpr (!enabled) return;
        wave = activeWave.load(std::memory_order_acquire);
        if (wave && wave <= waves) {
            owner.scanCounts = &owner.counts[wave - 1];
            ++owner.scanCounts->scans;
            event(Kind::ScanBegin, 0, 0, 0, wave);
        }
    }
    void pass() noexcept {
        if constexpr (enabled) if (owner.scanCounts) ++owner.scanCounts->passes;
    }
    void visit() noexcept {
        if constexpr (enabled) if (owner.scanCounts) {
            ++owner.scanCounts->visits;
            if (owner.shadowClosing == 0) ++owner.scanCounts->zeroClosingVisits;
        }
    }
    ~Scan() {
        if constexpr (!enabled) return;
        if (wave && wave <= waves) event(Kind::ScanEnd, 0, 0, 0, wave);
        owner.scanCounts = nullptr;
    }
};
struct Monitor {
    std::int64_t begin{};
    Monitor() noexcept { if constexpr (enabled) begin = now(); }
    ~Monitor() {
        if constexpr (!enabled) return;
        const auto end = now();
        if (owner.monitorCount == monitorCapacity) ++owner.monitorOverflow;
        else owner.monitors[owner.monitorCount++] = {begin, end};
    }
};
inline void peerBegin(std::size_t wave, std::int64_t begin) noexcept {
    if constexpr (!enabled) return;
    peers[wave].begin = begin;
    peers[wave].cpuBegin = cpuNow();
    activeWave.store(static_cast<unsigned>(wave + 1), std::memory_order_release);
}
inline void peerCloseBegin(std::size_t wave, std::size_t index) noexcept {
    if constexpr (enabled) peers[wave].closes[index].begin = now();
}
inline void peerCloseEnd(std::size_t wave, std::size_t index) noexcept {
    if constexpr (enabled) peers[wave].closes[index].end = now();
}
inline void peerEnd(std::size_t wave) noexcept {
    if constexpr (!enabled) return;
    peers[wave].end = now();
    peers[wave].cpuEnd = cpuNow();
}
inline void peerRetired(std::size_t wave, std::int64_t retired) noexcept {
    if constexpr (!enabled) return;
    peers[wave].retired = retired;
    activeWave.store(0, std::memory_order_release);
}
inline void printCounts(std::ostream& out, const Counts& value) {
    out << '[' << value.attempts << ',' << value.scans << ',' << value.passes
        << ',' << value.visits << ',' << value.zeroClosingVisits << ']';
}
inline void print(std::ostream& out) {
    out << "{\"enabled\":" << (enabled ? "true" : "false");
    if constexpr (enabled) {
        out << ",\"schema\":\"hub-close-diagnostic.v1\",\"event_overflow\":"
            << owner.eventOverflow << ",\"monitor_overflow\":" << owner.monitorOverflow
            << ",\"invalid_transitions\":" << owner.invalidTransitions
            << ",\"shadow_closing_final\":" << owner.shadowClosing
            << ",\"count_columns\":[\"attempts\",\"scans\",\"passes\",\"visits\",\"zero_closing_visits\"]"
            << ",\"peer_waves\":[";
        for (std::size_t i = 0; i < waves; ++i) {
            if (i) out << ',';
            const auto& peer = peers[i];
            out << "{\"wave\":" << i + 1 << ",\"begin_ns\":" << peer.begin
                << ",\"end_ns\":" << peer.end << ",\"cpu_begin_ns\":" << peer.cpuBegin
                << ",\"cpu_end_ns\":" << peer.cpuEnd << ",\"retired_ns\":" << peer.retired
                << ",\"closes\":[";
            for (std::size_t j = 0; j < closesPerWave; ++j) {
                if (j) out << ',';
                out << '[' << peer.closes[j].begin << ',' << peer.closes[j].end << ']';
            }
            out << "]}";
        }
        out << "],\"events\":[";
        for (std::size_t i = 0; i < owner.eventCount; ++i) {
            if (i) out << ',';
            const auto& value = owner.events[i];
            out << "{\"ns\":" << value.ns << ",\"kind\":\""
                << names[static_cast<unsigned>(value.kind)] << "\",\"wave\":" << value.wave
                << ",\"slot\":" << value.slot << ",\"generation\":" << value.generation
                << ",\"detail\":" << value.detail << ",\"closing\":" << value.closing
                << ",\"counts\":";
            printCounts(out, value.counts);
            out << '}';
        }
        out << "],\"monitors\":[";
        for (std::size_t i = 0; i < owner.monitorCount; ++i) {
            if (i) out << ',';
            out << '[' << owner.monitors[i].begin << ',' << owner.monitors[i].end << ']';
        }
        out << ']';
    }
    out << '}';
}
}  // namespace gamenet_hub_diagnostic
