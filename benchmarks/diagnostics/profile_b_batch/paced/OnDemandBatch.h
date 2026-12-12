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

#ifndef STUDY_CACHE_SLOTS
#define STUDY_CACHE_SLOTS 0
#endif

namespace study {
static_assert(STUDY_CACHE_SLOTS >= 0 && STUDY_CACHE_SLOTS <= 2);

struct CacheStats {
    std::atomic<unsigned> positions{}, workers{}, hits{}, returns{}, retired{};
};
inline CacheStats cacheStats;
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
        void operator()(BatchBlock* ptr) const noexcept;
    };
    using Lease = std::unique_ptr<BatchBlock, Release>;

    void destroy(BatchBlock* ptr) noexcept {
        delete ptr;
        released.fetch_add(1, std::memory_order_relaxed);
        live.fetch_sub(1, std::memory_order_release);
    }

    Lease acquire() noexcept;

private:
    Lease allocate() noexcept {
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

#if STUDY_CACHE_SLOTS > 0
// Only sharedBudget outlives all the worker threads. Leases belonging to a
// scoped budget always bypass the cache, including in the failure tests.
class OwnerCache {
public:
    static OwnerCache& local() noexcept {
        static thread_local OwnerCache instance;
        return instance;
    }

    BatchBlock* take() noexcept {
        if (!count_) return nullptr;
        ++hits_;
        return std::exchange(idle_[--count_], nullptr);
    }

    bool put(BatchBlock* block) noexcept {
        ++returns_;
        if (count_ == idle_.size()) return false;
        // Claim once per position, not once per send. Even many idle owners
        // together cannot sequester more than half of the global budget.
        if (count_ == positions_) {
            auto n = cacheStats.positions.load(std::memory_order_relaxed);
            do {
                if (n >= sharedBudget.limit / 2) return false;
            } while (!cacheStats.positions.compare_exchange_weak(
                n, n + 1, std::memory_order_relaxed));
            ++positions_;
        }
        block->used = 0;
        block->count = 0;
        idle_[count_++] = block;
        return true;
    }

    ~OwnerCache() {
        cacheStats.workers.fetch_add(1, std::memory_order_relaxed);
        cacheStats.hits.fetch_add(hits_, std::memory_order_relaxed);
        cacheStats.returns.fetch_add(returns_, std::memory_order_relaxed);
        cacheStats.retired.fetch_add(count_, std::memory_order_relaxed);
        // Direct deletion avoids returning a block to a dying TLS cache.
        while (count_) sharedBudget.destroy(idle_[--count_]);
        cacheStats.positions.fetch_sub(positions_, std::memory_order_relaxed);
    }

private:
    OwnerCache() = default;
    OwnerCache(const OwnerCache&) = delete;
    OwnerCache& operator=(const OwnerCache&) = delete;
    std::array<BatchBlock*, STUDY_CACHE_SLOTS> idle_{};
    unsigned count_{}, positions_{}, hits_{}, returns_{};
};
#endif

inline BatchBudget::Lease BatchBudget::acquire() noexcept {
#if STUDY_CACHE_SLOTS > 0
    if (this == &sharedBudget) {
        if (auto* block = OwnerCache::local().take()) return Lease(block, Release{this});
    }
#endif
    return allocate();
}

inline void BatchBudget::Release::operator()(BatchBlock* ptr) const noexcept {
#if STUDY_CACHE_SLOTS > 0
    if (budget == &sharedBudget && OwnerCache::local().put(ptr)) return;
#endif
    budget->destroy(ptr);
}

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
