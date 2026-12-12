// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0
#include "OnDemandBatch.h"
#include "../OwnerBatch.h"

#include <barrier>
#include <cassert>
#include <cstdio>
#include <stdexcept>
#include <thread>
#include <vector>

using study::OnDemandBatch;
using study::BatchBudget;
using Time = OnDemandBatch::Time;

int main() {
    auto direct = [](std::string_view bytes, auto times) {
        assert(!bytes.empty() && times.size() == 1);
        return true;
    };
    BatchBudget zero{0};
    OnDemandBatch off(zero);
    off.published();
    off.published();
    assert(off.offer("first", {}, false, direct));
    assert(!off.pending() && zero.denied == 1 && zero.live == 0);

    BatchBudget one{1};
    OnDemandBatch a(one), b(one);
    for (int i = 0; i < 4; ++i) {
        a.published();
        b.published();
    }
    assert(a.offer("ab", {}, false, direct) && one.live == 1);
    assert(!a.offer("cd", Time{} + std::chrono::seconds(1), true,
        [&](auto bytes, auto times) {
            assert(a.discard() == 0 && one.live == 1);
            assert(b.offer("e", {}, false, direct));
            assert(!b.pending() && one.denied == 1);
            assert(bytes == "abcd" && times.size() == 2 && times[0] < times[1]);
            return false;
        }));
    assert(one.live == 0 && one.acquired == one.released);
    assert(b.offer("f", {}, false, direct) && b.pending() == 1);
    assert(b.discard() == 1 && one.live == 0);
    assert(a.offer("x", {}, false, direct));
    try {
        a.offer("y", {}, false, [](auto, auto) -> bool { throw std::runtime_error("sink"); });
        assert(false);
    } catch (const std::runtime_error&) {}
    assert(!a.pending() && one.live == 0 && one.acquired == one.released);

    BatchBudget failing{1};
    OnDemandBatch oom(failing);
    for (int i = 0; i < 3; ++i) oom.published();
    failing.failNext = true;
    assert(oom.offer("a", {}, false, direct));
    assert(!oom.pending() && !failing.live && failing.failed == 1);
    assert(oom.offer("b", {}, false, direct) && oom.pending() == 1);
    int attempts = 0;
    assert(!oom.offer(std::string(OnDemandBatch::maxBytes, 'x'), {}, false,
        [&](auto bytes, auto) { ++attempts; assert(bytes == "b"); return false; }));
    assert(attempts == 1 && !oom.pending() && failing.live == 0);

    BatchBudget parallel{1};
    std::barrier sync(4);
    std::vector<std::jthread> threads;
    for (unsigned n = 0; n < 4; ++n) {
        threads.emplace_back([&] {
            OnDemandBatch route(parallel);
            for (int i = 0; i < 100; ++i) {
                route.published();
                route.published();
                sync.arrive_and_wait();
                assert(route.offer("x", {}, false, direct));
                sync.arrive_and_wait();
                assert(route.offer("y", {}, false, [](auto, auto) { return true; }));
                assert(route.pending() == 0);
            }
        });
    }
    threads.clear();
    assert(parallel.peak == 1 && parallel.denied == 300 && !parallel.live);
    assert(parallel.acquired == 100 && parallel.released == 100);

    BatchBudget limit{64};
    std::vector<std::unique_ptr<OnDemandBatch>> routes;
    for (int i = 0; i < 10000; ++i) routes.emplace_back(new OnDemandBatch(limit));
    assert(!limit.acquired && !limit.live);
    for (auto& route : routes) {
        route->published();
        route->published();
        assert(route->offer("one", {}, false, direct));
    }
    assert(limit.live == 64 && limit.peak == 64 && limit.denied == 9936);
    for (auto& route : routes) route->discard();
    assert(!limit.live && limit.released == 64);
    std::printf("{\"routes\":10000,\"fixed_bytes\":%zu,\"idle_bytes\":%zu,"
                "\"block_bytes\":%zu,\"peak\":64,\"denied\":9936,\"end\":0}\n",
                sizeof(study::OwnerBatch), sizeof(OnDemandBatch), sizeof(study::BatchBlock));
}
