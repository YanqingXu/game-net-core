// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0
#include "OnDemandBatch.h"

#include <barrier>
#include <cassert>
#include <cstdio>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace study;
constexpr unsigned slots = STUDY_CACHE_SLOTS;
static_assert(slots == 1 || slots == 2);

int main() {
    auto& b = sharedBudget;
    using Time = OnDemandBatch::Time;
    auto unused = [](auto, auto) { assert(false); return false; };
    if (b.limit == 1) {
        // A single global block must never get stranded on one idle owner.
        std::jthread worker([&] {
            auto first = b.acquire();
            assert(first && !b.acquire());
            first.reset();
            assert(!b.live && !cacheStats.positions);
        });
        worker.join();
        std::jthread next([&] { assert(b.acquire()); });
        next.join();
        assert(b.live == 0 && b.acquired == 2 && b.released == 2);
        return 0;
    }
    assert(b.limit == 64);

    std::jthread reentrant([&] {
        BatchBudget local{4};
        { auto shortLived = local.acquire(); assert(shortLived); }
        assert(local.released == 1 && !local.live && !b.live);
        b.failNext = true;
        assert(!b.acquire() && b.failed == 1 && b.live == 0);
        OnDemandBatch route;
        route.published();
        route.published();
        assert(route.offer("old", Time{}, false, unused));
        assert(!route.offer(" generation", Time{}, false, [&](auto wire, auto times) {
            assert(!route.discard() && b.live == 1);
            auto nested = b.acquire();
            assert(nested && nested->bytes.data() != wire.data() && b.live == 2);
            nested->bytes[0] = '!';
            assert(wire == "old generation" && times.size() == 2);
            return false;
        }));
        assert(!route.pending() && b.live == slots);
        auto allocations = b.acquired.load();
        OnDemandBatch other;
        other.published();
        other.published();
        Time now = Time{} + std::chrono::seconds(1);
        assert(other.offer("x", now, false, unused));
        try {
            other.offer({}, now, true, [&](auto wire, auto times) -> bool {
                assert(wire == "x" && times.size() == 1 && times.front() == now);
                throw std::runtime_error("disconnect");
            });
            assert(false);
        } catch (const std::runtime_error&) {}
        assert(!other.pending() && b.acquired == allocations && b.live == slots);
    });
    reentrant.join();
    assert(b.live == 0 && !cacheStats.positions && b.released == b.acquired);
    assert(cacheStats.hits == 1 && cacheStats.retired == slots);

    // One worker fills the whole budget, then returns its blocks while a
    // different worker competes for the non-retained part.
    std::barrier gate(3);
    std::jthread a([&] {
        std::vector<BatchBudget::Lease> leases;
        for (unsigned i = 0; i < 64; ++i) {
            leases.push_back(b.acquire());
            assert(leases.back());
        }
        gate.arrive_and_wait();
        gate.arrive_and_wait();
        leases.clear();
        gate.arrive_and_wait();
        gate.arrive_and_wait();
        gate.arrive_and_wait();
    });
    std::jthread c([&] {
        gate.arrive_and_wait();
        OnDemandBatch waiting;
        waiting.published();
        waiting.published();
        int direct = 0;
        assert(waiting.offer("z", Time{}, false, [&](auto wire, auto times) {
            ++direct;
            return wire == "z" && times.size() == 1;
        }));
        assert(!waiting.pending() && direct == 1);
        gate.arrive_and_wait();
        gate.arrive_and_wait();
        std::vector<BatchBudget::Lease> leases;
        for (unsigned i = 0; i < 64 - slots; ++i) {
            leases.push_back(b.acquire());
            assert(leases.back());
        }
        assert(!b.acquire());
        leases.clear();
        gate.arrive_and_wait();
        gate.arrive_and_wait();
    });
    gate.arrive_and_wait();
    assert(b.live == 64 && b.peak == 64);
    gate.arrive_and_wait();
    gate.arrive_and_wait();
    gate.arrive_and_wait();
    const unsigned idle = b.live.load();
    assert(idle == slots * 2 && cacheStats.positions == idle);
    gate.arrive_and_wait();
    a.join();
    c.join();
    assert(!cacheStats.positions && !b.live && b.released == b.acquired);
    assert(b.denied == 2 && cacheStats.retired == 3 * slots);
    std::printf("{\"slots\":%u,\"idle\":%u,\"bytes\":%zu,\"peak\":64,\"end\":0}\n",
                slots, idle, idle * sizeof(BatchBlock));
}
