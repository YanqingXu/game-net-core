// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

namespace hp0 {

// Private, native-endian child-to-observer record. The low byte identifies
// the layout version. The original allocation-only report had no header.
inline constexpr std::uint64_t kProbeMagic = 0x48503050524F4202ULL;

struct ProbeReport {
    std::uint64_t magic;
    std::uint64_t allocations;
    std::uint64_t copiedBytes;
};
static_assert(sizeof(ProbeReport) == 24);

}  // namespace hp0
