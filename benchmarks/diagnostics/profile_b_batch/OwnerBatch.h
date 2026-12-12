// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <utility>

namespace study {

class OwnerBatch {
public:
    using Time = std::chrono::steady_clock::time_point;
    static constexpr std::size_t maxBytes = 32 * 1024;
    static constexpr std::size_t maxFrames = 64;

    // Sole producer. Never promise a successor before the FIFO accepts it.
    void published() noexcept {
        published_.store(published_.load(std::memory_order_relaxed) + 1,
                         std::memory_order_release);
    }

    // Remaining operations belong exclusively to this generation's I/O owner.
    std::size_t pending() const noexcept { return count_; }

    std::size_t discard() noexcept {
        size_ = 0;
        return std::exchange(count_, 0);
    }

    template<class Send>
    bool offer(std::string_view bytes, Time finished, bool closing, Send&& send) {
        ++consumed_;
        const bool more = !closing &&
            published_.load(std::memory_order_acquire) > consumed_;
        if (bytes.empty()) return flush(send);
        if (bytes.size() > maxBytes - size_ && !flush(send)) return false;
        if (!count_ && (!more || bytes.size() >= maxBytes)) {
            return send(bytes, std::span<const Time>(&finished, 1));
        }
        std::memcpy(storage_.data() + size_, bytes.data(), bytes.size());
        size_ += bytes.size();
        times_[count_++] = finished;
        if (more && count_ < maxFrames && size_ < maxBytes) return true;
        return flush(send);
    }

private:
    template<class Send>
    bool flush(Send& send) {
        if (!count_) return true;
        const std::string_view bytes(storage_.data(), size_);
        const std::span<const Time> times(times_.data(), count_);
        // Synchronous endpoint submission may re-enter disconnect. Ordinary
        // output posts cannot run recursively or overwrite the borrowed bytes.
        discard();
        return send(bytes, times);
    }

    std::atomic<std::uint64_t> published_{0};
    std::uint64_t consumed_{};
    std::array<char, maxBytes> storage_;
    std::array<Time, maxFrames> times_;
    std::size_t count_{};
    std::size_t size_{};
};

} // namespace study
