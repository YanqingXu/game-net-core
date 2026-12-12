// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0
#include "OwnerBatch.h"

#include <cassert>
#include <string>
#include <vector>

using study::OwnerBatch;

int main() {
    using namespace std::chrono_literals;
    using Time = OwnerBatch::Time;
    OwnerBatch b;
    std::vector<std::string> writes;
    auto accept = [&](std::string_view wire, auto times) {
        assert(b.pending() == 0 && !times.empty());
        writes.emplace_back(wire);
        return true;
    };

    // Callback ran before the producer reported successful admission.
    assert(b.offer("a", Time{}, false, accept));
    b.published();
    assert(writes == std::vector<std::string>{"a"});

    b.published();
    b.published();
    assert(b.offer("b", Time{} + 1ms, false, accept));
    assert(b.pending() == 1 && writes.size() == 1);
    assert(b.offer("c", Time{} + 2ms, false, [&](auto bytes, auto times) {
        assert(times.size() == 2 && times[1] - times[0] == 1ms);
        return accept(bytes, times);
    }));
    assert(writes.back() == "bc" && b.pending() == 0);

    for (unsigned i = 0; i < 65; ++i) b.published();
    for (unsigned i = 0; i < 65; ++i) assert(b.offer("x", Time{}, false, accept));
    assert(writes.size() == 4 && writes[2] == std::string(64, 'x') && writes[3] == "x");

    std::string large(OwnerBatch::maxBytes, 'z');
    for (unsigned i = 0; i < 5; ++i) b.published();
    assert(b.offer("p", Time{}, false, accept));
    assert(b.offer(large, Time{}, false, accept));
    assert(writes[4] == "p" && writes[5] == large && b.pending() == 0);
    assert(b.offer("q", Time{}, false, accept));
    large.push_back('!');
    assert(b.offer(large, Time{}, false, accept));
    assert(writes[6] == "q" && writes[7] == large);
    assert(b.offer("tail", Time{}, false, accept) && !b.pending());

    // A normal close with no bytes must flush even if later work exists.
    b.published(); b.published(); b.published();
    assert(b.offer("z", Time{}, false, accept));
    assert(b.offer({}, Time{}, true, accept));
    assert(!b.pending() && writes.back() == "z");
    assert(b.offer("done", Time{}, true, accept));
    assert(!b.pending() && writes.back() == "done");

    OwnerBatch refused;
    refused.published(); refused.published();
    assert(refused.offer("x", Time{}, false, accept));
    int attempts = 0;
    assert(!refused.offer("y", Time{}, false, [&](auto bytes, auto times) {
        ++attempts;
        assert(bytes == "xy" && times.size() == 2);
        assert(refused.discard() == 0);  // re-entrant disconnect
        return false;
    }));
    assert(attempts == 1 && refused.pending() == 0);

    OwnerBatch revoked;
    revoked.published(); revoked.published();
    assert(revoked.offer("stale", Time{}, false, accept));
    assert(revoked.discard() == 1 && revoked.discard() == 0);
    assert(revoked.pending() == 0 && writes.back() == "done");
}
