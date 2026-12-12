// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <sched.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <ostream>

namespace placement {
// Role order in the evidence: base, logic, I/O 0, I/O 1, then clients 0..3.
// Each role writes its own row. The base reads all rows only after joins.
inline std::array<int, 4> cpus{}, clientPorts{}, ownerPorts{};
inline std::array<int, 8> tids{}, entry{}, exitCpu{};
inline std::atomic<unsigned> nextOwner{}, opened{};

inline void check(bool ok) {
    if (!ok) {
        std::fputs("Profile B affinity or owner mapping failed\n", stderr);
        std::abort();
    }
}

inline int verify(int cpu) {
    cpu_set_t set;
    check(::sched_getaffinity(0, sizeof(set), &set) == 0 &&
          CPU_COUNT(&set) == 1 && CPU_ISSET(cpu, &set));
    const int current = ::sched_getcpu();
    check(current == cpu);
    return current;
}

struct Binding {
    int role{-1}, cpu{-1}, connections{};
    ~Binding() {
        if (role > 0) exitCpu[role] = verify(cpu);
    }
};
inline thread_local Binding self;

inline void pin(unsigned role) {
    check(role < tids.size() && self.role == -1);
    const int cpu = cpus[role < 4 ? role : 0];
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    check(::sched_setaffinity(0, sizeof(set), &set) == 0);
    self.role = static_cast<int>(role);
    self.cpu = cpu;
    tids[role] = ::gettid();
    entry[role] = verify(cpu);
}

inline void setup() {
    cpu_set_t allowed;
    check(::sched_getaffinity(0, sizeof(allowed), &allowed) == 0);
    unsigned n = 0;
    for (int i = 0; i < CPU_SETSIZE && n < cpus.size(); ++i) {
        if (CPU_ISSET(i, &allowed)) cpus[n++] = i;
    }
    check(n == cpus.size());
    exitCpu.fill(-1);
    pin(0);
}

inline void worker() {
    const unsigned index = nextOwner.fetch_add(1);
    check(index < 2);
    pin(2 + index);
}

inline void connected(int port) {
    check((self.role == 2 || self.role == 3) && self.connections < 2);
    ownerPorts[2 * (self.role - 2) + self.connections++] = port;
}

inline void report(std::ostream& out) {
    exitCpu[0] = verify(cpus[0]);
    check(entry == exitCpu && nextOwner == 2);
    for (int i = 0; i < 4; ++i)
        check(clientPorts[i] > 0 && clientPorts[i] == ownerPorts[2 * (i % 2) + i / 2]);
    auto emit = [&](const char* field, const auto& a) {
        out << ",\"" << field << "\":[";
        for (unsigned i = 0; i < a.size(); ++i) out << (i ? "," : "") << a[i];
        out << ']';
    };
    emit("start_cpu", entry);
    emit("end_cpu", exitCpu);
    emit("tids", tids);
    emit("client_ports", clientPorts);
    emit("owner_ports", ownerPorts);
}
} // namespace placement
