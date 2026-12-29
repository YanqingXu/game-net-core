// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "BulkFrame.h"

#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "failed at %d\n", __LINE__); std::abort(); } } while (false)

int main() {
    using gateway::BulkFrame;
    constexpr std::size_t block = 16384;
    std::string frame("\x00\x40\x00\x00", 4);
    for (unsigned i = 0; i != 256; ++i) {
        frame.push_back(static_cast<char>(i));
        frame.append(block - 1, 'x');
    }
    const std::string_view bytes = frame;
    CHECK(BulkFrame::size == frame.size());
    CHECK(BulkFrame::complete(bytes));
    CHECK(BulkFrame::decoded(bytes.substr(4)));
    for (std::size_t step : {8191, 16383, 16384, 16385, 32772}) {
        for (std::size_t offset = 0; offset < bytes.size(); offset += step)
            CHECK(BulkFrame::matches(offset, bytes.substr(offset, step)));
    }
    for (std::size_t i = 0; i < 5; ++i) {
        CHECK(BulkFrame::matches(i, bytes.substr(i, 1)));
        CHECK(BulkFrame::matches(i, bytes.substr(i)));
    }
    for (std::size_t i : {0u, 1u, 2u, 3u, 4u, 5u, 16387u, 16388u, 4177924u, 4194307u}) {
        frame[i] ^= 1;
        CHECK(!BulkFrame::matches(i, bytes.substr(i, 1)));
        CHECK(!BulkFrame::complete(bytes));
        if (i >= 4) CHECK(!BulkFrame::decoded(bytes.substr(4)));
        frame[i] ^= 1;
    }
    CHECK(!BulkFrame::matches(0, {}));
    CHECK(!BulkFrame::matches(bytes.size(), "x"));
    CHECK(!BulkFrame::matches(std::numeric_limits<std::size_t>::max(), "x"));
    CHECK(!BulkFrame::matches(bytes.size()-1, "xx"));
    CHECK(!BulkFrame::decoded(bytes.substr(5)));
    CHECK(!BulkFrame::decoded(bytes.substr(3)));
    CHECK(!BulkFrame::complete(bytes.substr(0, bytes.size()-1)));
    frame += 'x';
    CHECK(!BulkFrame::complete(frame));
    std::puts("CR6.3 bulk wire and decoded-body checks passed");
}
