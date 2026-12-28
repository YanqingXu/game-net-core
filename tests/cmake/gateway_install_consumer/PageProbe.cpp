// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

// Diagnostic target only. Run on the coordinator while it holds no loop
// state. Never read the contents of a page or persist a virtual address.
#include "Scenario.h"

#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>

namespace gateway {
namespace {
struct Lifetime {
    DWORD id;
    FILETIME created;
    bool operator==(const Lifetime& other) const {
        return id == other.id && ::CompareFileTime(&created, &other.created) == 0;
    }
};

template<class T, std::size_t N>
struct Ordinals {
    std::array<T, N> known{};
    std::size_t used{};
    std::size_t get(T value) {
        for (std::size_t i = 0; i < used; ++i)
            if (known[i] == value) return i + 1;
        GW_CHECK(used < N);
        known[used++] = value;
        return used;
    }
};

bool collect(std::array<Lifetime, 32>& current, std::size_t& count) {
    count = 0;
    const auto snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    GW_CHECK(snapshot != INVALID_HANDLE_VALUE);
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    GW_CHECK(::Thread32First(snapshot, &entry));
    do {
        if (entry.th32OwnerProcessID != ::GetCurrentProcessId()) continue;
        const auto thread = ::OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ThreadID);
        // A transient worker can exit between enumeration and OpenThread.
        // Discard the entire census, including a recycled thread id.
        if (!thread || ::GetProcessIdOfThread(thread) != ::GetCurrentProcessId()) {
            if (thread) GW_CHECK(::CloseHandle(thread));
            GW_CHECK(::CloseHandle(snapshot));
            return false;
        }
        FILETIME birth{}, end{}, kernel{}, user{};
        GW_CHECK(::GetThreadTimes(thread, &birth, &end, &kernel, &user));
        GW_CHECK(::CloseHandle(thread));
        GW_CHECK(count < current.size());
        current[count++] = {entry.th32ThreadID, birth};
    } while (::Thread32Next(snapshot, &entry));
    GW_CHECK(::GetLastError() == ERROR_NO_MORE_FILES && ::CloseHandle(snapshot));
    return count != 0;
}

void threads() {
    static Ordinals<Lifetime, 256> identities;
    std::array<Lifetime, 32> current{};
    std::size_t count{};
    for (unsigned attempt = 0; !collect(current, count); ++attempt) GW_CHECK(attempt < 3);
    for (std::size_t i = 0; i < count; ++i)
        std::printf(" %zu", identities.get(current[i]));
    std::printf("\n");
}
}  // namespace

void inspectPages(std::size_t ticket) {
    static Ordinals<std::uintptr_t, 4096> regions;
    SYSTEM_INFO sys{};
    ::GetSystemInfo(&sys);
    const auto page = sys.dwPageSize;
    const auto heap = ::GetProcessHeap();
    MEMORY_BASIC_INFORMATION home{};
    GW_CHECK(::VirtualQuery(heap, &home, sizeof(home)) == sizeof(home));
    const auto root = regions.get(reinterpret_cast<std::uintptr_t>(home.AllocationBase));
    std::printf("pages begin %zu %lu %lu %zu", ticket, ::GetCurrentProcessId(), page, root);
    threads();
    std::uintptr_t next = 0;
    const auto last = reinterpret_cast<std::uintptr_t>(sys.lpMaximumApplicationAddress);
    std::size_t committed = 0;
    while (next <= last) {
        MEMORY_BASIC_INFORMATION info{};
        GW_CHECK(::VirtualQuery(reinterpret_cast<void*>(next), &info, sizeof(info)) == sizeof(info));
        const auto first = reinterpret_cast<std::uintptr_t>(info.BaseAddress);
        GW_CHECK(first == next && first + info.RegionSize > next && info.RegionSize % page == 0);
        next += info.RegionSize;
        if (info.Type != MEM_PRIVATE || info.State != MEM_COMMIT) continue;
        const auto base = reinterpret_cast<std::uintptr_t>(info.AllocationBase);
        const auto n = info.RegionSize / page;
        committed += n;
        std::printf("pages range %zu %zu %zu %d\n", regions.get(base), (first-base)/page, n,
                    (info.Protect & PAGE_GUARD) != 0);
    }
    PROCESS_MEMORY_COUNTERS_EX counters{};
    GW_CHECK(::GetProcessMemoryInfo(::GetCurrentProcess(),
             reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters)));
    std::printf("pages end %zu %zu %zu %zu\n", ticket, committed, counters.PrivateUsage, counters.WorkingSetSize);
}
}  // namespace gateway
