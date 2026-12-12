// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <span>
#include <string_view>
#include <utility>

namespace study {
using BatchTime = std::chrono::steady_clock::time_point;

struct BatchBlock {
    std::array<char, 32768> bytes;
    std::array<BatchTime, 64> times;
    std::size_t used{};
    std::size_t count{};
};

struct BatchBudget {
    explicit BatchBudget(unsigned capacity) : limit(capacity) {}
    const unsigned limit;
    std::atomic<unsigned> live{}, peak{}, acquired{}, released{}, denied{}, failed{};
#ifdef STUDY_TEST_FAILURE
    bool failNext{};
#endif

    struct Release {
        BatchBudget* budget;
        void operator()(BatchBlock* ptr) const noexcept {
            delete ptr;
            budget->released.fetch_add(1, std::memory_order_relaxed);
            budget->live.fetch_sub(1, std::memory_order_release);
        }
    };
    using Lease = std::unique_ptr<BatchBlock, Release>;

    Lease acquire() noexcept {
        auto inUse = live.load(std::memory_order_relaxed);
        do {
            if (inUse >= limit) {
                denied.fetch_add(1, std::memory_order_relaxed);
                return Lease(nullptr, Release{this});
            }
        } while (!live.compare_exchange_weak(inUse, inUse + 1, std::memory_order_acquire));
        auto high = peak.load(std::memory_order_relaxed);
        while (high <= inUse && !peak.compare_exchange_weak(
            high, inUse + 1, std::memory_order_relaxed)) {}
        BatchBlock* block = nullptr;
#ifdef STUDY_TEST_FAILURE
        if (!std::exchange(failNext, false))
#endif
            block = new (std::nothrow) BatchBlock;
        if (block) {
            acquired.fetch_add(1, std::memory_order_relaxed);
        } else {
            failed.fetch_add(1, std::memory_order_relaxed);
            live.fetch_sub(1, std::memory_order_release);
        }
        return Lease(block, Release{this});
    }
};

#ifndef STUDY_BLOCKS
#define STUDY_BLOCKS 64
#endif
inline BatchBudget sharedBudget{STUDY_BLOCKS};

class OnDemandBatch {
public:
    using Time = BatchTime;
    static constexpr std::size_t maxBytes = 32768;
    static constexpr std::size_t maxFrames = 64;

    explicit OnDemandBatch(BatchBudget& budget = sharedBudget)
        : block_(nullptr, BatchBudget::Release{&budget}) {}

    // The sole logic producer publishes only accepted owner callbacks.
    void published() noexcept {
        published_.store(published_.load(std::memory_order_relaxed) + 1,
                         std::memory_order_release);
    }

    // The remaining methods run exclusively on this route's I/O owner.
    std::size_t pending() const noexcept { return block_ ? block_->count : 0; }

    std::size_t discard() noexcept {
        const auto count = pending();
        block_.reset();
        return count;
    }

    template<class Send>
    bool offer(std::string_view bytes, Time finished, bool closing, Send&& send) {
        ++consumed_;
        const bool more = !closing &&
            published_.load(std::memory_order_acquire) > consumed_;
        if (bytes.empty()) return flush(send);
        if (block_ && bytes.size() > maxBytes - block_->used && !flush(send)) return false;
        if (!block_) {
            if (more && bytes.size() < maxBytes) block_ = block_.get_deleter().budget->acquire();
            if (!block_) return send(bytes, std::span<const Time>(&finished, 1));
        }
        auto& b = *block_;
        std::memcpy(b.bytes.data() + b.used, bytes.data(), bytes.size());
        b.used += bytes.size();
        b.times[b.count++] = finished;
        if (more && b.count < maxFrames && b.used < maxBytes) return true;
        return flush(send);
    }

private:
    template<class Send>
    bool flush(Send& send) {
        if (!block_) return true;
        // Disconnect can re-enter discard(). Keep the borrowed data and the
        // reservation alive until the synchronous call returns or unwinds.
        auto held = std::move(block_);
        return send(std::string_view(held->bytes.data(), held->used),
                    std::span<const Time>(held->times.data(), held->count));
    }

    std::atomic<std::uint64_t> published_{};
    std::uint64_t consumed_{};
    BatchBudget::Lease block_;
};
} // namespace study
