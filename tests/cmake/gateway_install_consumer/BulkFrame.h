// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <string_view>

namespace gateway {

// Independent CR4 wire oracle. No dependency on the sender or PacketFramer.
struct BulkFrame {
    static constexpr std::size_t block = 16 * 1024;
    static constexpr std::string_view header{"\x00\x40\x00\x00", 4};
    static constexpr std::size_t size = header.size() + 256 * block;

    static bool matches(std::size_t offset, std::string_view bytes) {
        if (bytes.empty() || offset >= size || bytes.size() > size - offset) return false;
        if (offset < header.size()) {
            const auto part = header.substr(offset, bytes.size());
            if (!bytes.starts_with(part)) return false;
            bytes.remove_prefix(part.size());
            offset += part.size();
        }
        // The prefix can itself be split across callbacks.
        if (bytes.empty()) return true;
        offset -= header.size();
        static constexpr auto filler = [] {
            std::array<char, block> data{};
            data.fill('x');
            return data;
        }();
        while (!bytes.empty()) {
            if (offset % block == 0) {
                if (static_cast<unsigned char>(bytes.front()) != offset / block) return false;
                bytes.remove_prefix(1);
                ++offset;
            }
            const auto n = (std::min)(block - offset % block, bytes.size());
            if (bytes.substr(0, n) != std::string_view(filler.data(), n)) return false;
            bytes.remove_prefix(n);
            offset += n;
        }
        return true;
    }

    static bool complete(std::string_view frame) {
        return frame.size() == size && matches(0, frame);
    }

    static bool decoded(std::string_view body) {
        return body.size() == size - header.size() && matches(header.size(), body);
    }
};

}  // namespace gateway
