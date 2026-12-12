// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "gamenet/experimental/io_uring/IoUringCompletionEngine.h"

#include "gamenet/core/net/EventLoop.h"
#include "gamenet/core/net/InetAddress.h"

#include <linux/io_uring.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

namespace gamenet::experimental::io_uring {

#ifdef GAMENET_TEST_IO_URING_SUBMIT
// Only the isolated IOE-X2 contract target substitutes this call.
long submitForTesting(int ringFd, unsigned requested);
#endif

namespace {

constexpr std::uint64_t kCancelCqeBit = std::uint64_t{1} << 63U;
constexpr std::uint32_t kMaximumGeneration = 0x7fffffffU;
constexpr std::size_t kMaximumRingEntries = 4096;
// Retry a transient signal inline, then return control to the owner even
// under continuous interruption. No interrupted SQE has been consumed.
constexpr unsigned kMaxEnterAttempts = 8;

std::system_error systemError(const char* operation, int error = errno) {
    return std::system_error(error, std::generic_category(), operation);
}

IoUringCompletionEngineOptions validatedOptions(
    gamenet::net::EventLoop* ownerLoop,
    IoUringCompletionEngineOptions options) {
    if (ownerLoop == nullptr || options.entries == 0 ||
        options.entries > kMaximumRingEntries || options.maxOperations == 0 ||
        options.maxOperations > std::numeric_limits<std::uint32_t>::max() ||
        options.maxCompletionsPerWait == 0 ||
        options.maxBytesPerOperation == 0 || options.maxOwnedBytes == 0 ||
        options.maxBytesPerOperation > options.maxOwnedBytes) {
        throw std::invalid_argument(
            "IoUringCompletionEngine requires finite positive owner and budgets");
    }
    return options;
}

std::uint64_t encodeIdentity(
    IoUringOperationIdentity identity,
    bool cancel) noexcept {
    const auto encoded =
        (static_cast<std::uint64_t>(identity.generation) << 32U) |
        (static_cast<std::uint64_t>(identity.slot) + 1U);
    return cancel ? encoded | kCancelCqeBit : encoded;
}

IoUringOperationIdentity decodeIdentity(std::uint64_t value) noexcept {
    value &= ~kCancelCqeBit;
    const auto encodedSlot = static_cast<std::uint32_t>(value);
    if (encodedSlot == 0) return {};
    return {
        .slot = encodedSlot - 1U,
        .generation = static_cast<std::uint32_t>(value >> 32U),
    };
}

bool isCancelIdentity(std::uint64_t value) noexcept {
    return (value & kCancelCqeBit) != 0;
}

int boundedPollTimeout(std::chrono::milliseconds timeout) noexcept {
    if (timeout <= std::chrono::milliseconds::zero()) return 0;
    if (timeout.count() >= INT_MAX) return INT_MAX;
    return static_cast<int>(timeout.count());
}

// Owner-only. Admission reserves space before publication, so an overflow
// here would lose an already accepted kernel or consumer obligation.
template <typename T>
class FixedQueue {
    static_assert(std::is_nothrow_move_constructible_v<T>);
    static_assert(std::is_nothrow_move_assignable_v<T>);

public:
    explicit FixedQueue(std::size_t capacity = 0) : entries_(capacity) {}

    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }
    bool full() const noexcept { return size_ == entries_.size(); }

    void push(T value) noexcept {
        if (full()) std::terminate();
        entries_[tail_] = std::move(value);
        if (++tail_ == entries_.size()) tail_ = 0;
        ++size_;
    }

    T pop() noexcept {
        if (empty()) std::terminate();
        auto value = std::move(entries_[head_]);
        if (++head_ == entries_.size()) head_ = 0;
        --size_;
        return value;
    }

private:
    std::vector<T> entries_;
    std::size_t head_{};
    std::size_t tail_{};
    std::size_t size_{};
};

}  // namespace

class IoUringCompletionEngineImpl {
public:
    struct OperationSlot {
        std::uint32_t generation{};
        std::uint32_t nextFree{};
        bool active{};
        bool noticePending{};
        bool submitted{};
        bool cancelQueued{};
        IoUringOperationKind kind{IoUringOperationKind::Receive};
        gamenet::net::SocketFd socket{gamenet::net::kInvalidSocket};
        std::vector<std::byte> storage;
        std::shared_ptr<void> lease;
        sockaddr_storage peer{};
        socklen_t peerLength{sizeof(sockaddr_storage)};
        std::size_t reservedBytes{};
    };

    IoUringCompletionEngineImpl(
        gamenet::net::EventLoop* ownerLoop,
        IoUringCompletionEngineOptions options)
        : ownerLoop_(ownerLoop),
          options_(validatedOptions(ownerLoop, options)),
          slots_(options_.maxOperations),
          readyNotices_(options_.maxOperations) {
        // A fixed owner-only chain; terminal notices keep their slots until
        // takeNextNotice(), not merely until the native CQE is decoded.
        for (std::size_t index = 0; index < slots_.size(); ++index) {
            slots_[index].nextFree = static_cast<std::uint32_t>(index + 1);
        }
        try {
            setupRing();
            probeRequiredOperations();
            pendingSubmissions_ = FixedQueue<std::uint64_t>(ringEntries_);
        } catch (...) {
            closeRing();
            throw;
        }
    }

    ~IoUringCompletionEngineImpl() {
        if (!ownerLoop_->isInLoopThread() ||
            phase_ != IoUringPhase::Shutdown || !quiescent() ||
            !readyNotices_.empty() || ownedBytes_ != 0) {
            std::terminate();
        }
        closeRing();
    }

    IoUringCompletionEngineOptions options() const noexcept {
        return options_;
    }

    IoUringPhase phase() const noexcept {
        return phase_;
    }

    IoUringCompletionEngineMetrics metrics() const noexcept {
        return {
            .ringEntries = ringEntries_,
            .operationsAccepted = operationsAccepted_,
            .sqFullRejections = sqFullRejections_,
            .operationLimitRejections = operationLimitRejections_,
            .payloadRejections = payloadRejections_,
            .byteLimitRejections = byteLimitRejections_,
            .cancelRequests = cancelRequests_,
            .cancelCqes = cancelCqes_,
            .terminalNotices = terminalNotices_,
            .cancelledOperations = cancelledOperations_,
            .staleCqes = staleCqes_,
            .shutdownTimeouts = shutdownTimeouts_,
            .crossDomainFallbacks = 0,
            .activeOperations = activeOperations_,
            .pendingSubmissions = pendingSubmissions_.size(),
            .pendingCancelCompletions = pendingCancelCompletions_,
            .readyNotices = readyNotices_.size(),
            .ownedBytes = ownedBytes_,
            .maxActiveOperations = maxActiveOperations_,
            .maxReadyNotices = maxReadyNotices_,
            .maxOwnedBytes = maxOwnedBytes_,
        };
    }

    gamenet::net::SocketFd completionDescriptor() const noexcept {
        return ringFd_;
    }

    IoUringSubmissionOutcome enqueueAccept(
        gamenet::net::SocketFd listenSocket,
        std::shared_ptr<void> lease) {
        return enqueue(
            IoUringOperationKind::Accept,
            listenSocket,
            {},
            0,
            nullptr,
            std::move(lease));
    }

    IoUringSubmissionOutcome enqueueConnect(
        gamenet::net::SocketFd socket,
        const gamenet::net::InetAddress& peer,
        std::shared_ptr<void> lease) {
        return enqueue(
            IoUringOperationKind::Connect,
            socket,
            {},
            0,
            &peer,
            std::move(lease));
    }

    IoUringSubmissionOutcome enqueueRecv(
        gamenet::net::SocketFd socket,
        std::size_t maximumBytes,
        std::shared_ptr<void> lease) {
        return enqueue(
            IoUringOperationKind::Receive,
            socket,
            {},
            maximumBytes,
            nullptr,
            std::move(lease));
    }

    IoUringSubmissionOutcome enqueueSend(
        gamenet::net::SocketFd socket,
        std::string_view payload,
        std::shared_ptr<void> lease) {
        return enqueue(
            IoUringOperationKind::Send,
            socket,
            payload,
            payload.size(),
            nullptr,
            std::move(lease));
    }

    IoUringFlushOutcome flush() {
        assertOwnerThread();
        return flushOnce();
    }

    IoUringCancelResult cancel(IoUringOperationIdentity identity) {
        assertOwnerThread();
        if (phase_ == IoUringPhase::Shutdown) {
            return IoUringCancelResult::RejectedShutdown;
        }
        auto* slot = currentSlot(identity);
        if (slot == nullptr) return IoUringCancelResult::RejectedInvalid;
        if (!slot->submitted) {
            return IoUringCancelResult::RejectedNotSubmitted;
        }
        if (slot->cancelQueued) {
            return IoUringCancelResult::AlreadyRequested;
        }
        auto* sqe = reserveSqe();
        if (sqe == nullptr) {
            ++sqFullRejections_;
            return IoUringCancelResult::SubmissionQueueFull;
        }
        sqe->opcode = IORING_OP_ASYNC_CANCEL;
        sqe->addr = encodeIdentity(identity, false);
        sqe->cancel_flags = 0;
        sqe->user_data = encodeIdentity(identity, true);
        publishSqe(sqe);
        slot->cancelQueued = true;
        ++cancelRequests_;
        return IoUringCancelResult::Accepted;
    }

    IoUringWaitProgress wait(std::chrono::milliseconds timeout) {
        assertOwnerThread();
        if (phase_ == IoUringPhase::Shutdown) return {};
        IoUringWaitProgress progress;
        try {
            flushAllOrThrow();
        } catch (const std::system_error&) {
            // IOE-X2: a failed suffix must not hide CQEs for a submitted
            // prefix. Consume one bounded batch and still report the failure.
            if (phase_ == IoUringPhase::Quiescing) drainCompletionQueue(progress);
            throw;
        }
        drainCompletionQueue(progress);
        if (progress.completionQueueEntries == 0 &&
            timeout > std::chrono::milliseconds::zero()) {
            pollfd descriptor{
                .fd = ringFd_,
                .events = POLLIN,
                .revents = 0,
            };
            int result = 0;
            do {
                result = ::poll(&descriptor, 1, boundedPollTimeout(timeout));
            } while (result < 0 && errno == EINTR);
            if (result < 0) throw systemError("poll(io_uring)");
            progress.timedOut = result == 0;
            if (result > 0) drainCompletionQueue(progress);
        }
        if (phase_ == IoUringPhase::Quiescing) driveQuiesce();
        return progress;
    }

    std::optional<IoUringCompletionNotice> takeNextNotice() {
        assertOwnerThread();
        if (readyNotices_.empty()) return std::nullopt;
        auto notice = readyNotices_.pop();
        const auto identity = notice.identity();
        if (!identity.valid() || identity.slot >= slots_.size() ||
            slots_[identity.slot].generation != identity.generation ||
            !slots_[identity.slot].noticePending) {
            throw std::logic_error(
                "io_uring terminal notice lost its reserved operation slot");
        }
        slots_[identity.slot].noticePending = false;
        if (notice.reservedBytes_ > ownedBytes_) {
            throw std::logic_error("io_uring owned-byte accounting underflow");
        }
        ownedBytes_ -= notice.reservedBytes_;
        notice.reservedBytes_ = 0;
        slots_[identity.slot].nextFree = freeSlotHead_;
        freeSlotHead_ = identity.slot;
        return notice;
    }

    void beginQuiesce() {
        assertOwnerThread();
        if (phase_ == IoUringPhase::Shutdown) return;
        phase_ = IoUringPhase::Quiescing;
        driveQuiesce();
    }

    bool quiescent() const noexcept {
        return activeOperations_ == 0 && pendingSubmissions_.empty() &&
            pendingCancelCompletions_ == 0;
    }

    IoUringShutdownResult shutdown(std::chrono::milliseconds timeout) {
        assertOwnerThread();
        if (phase_ == IoUringPhase::Shutdown) {
            return IoUringShutdownResult::Drained;
        }
        beginQuiesce();
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (!quiescent()) {
            driveQuiesce();
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                ++shutdownTimeouts_;
                return IoUringShutdownResult::TimedOut;
            }
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - now);
            (void)wait(std::min(remaining, std::chrono::milliseconds(50)));
        }
        phase_ = IoUringPhase::Shutdown;
        return IoUringShutdownResult::Drained;
    }

private:
    void assertOwnerThread() const {
        ownerLoop_->assertInLoopThread();
    }

    void setupRing() {
        io_uring_params parameters{};
        const auto result = ::syscall(
            __NR_io_uring_setup,
            static_cast<unsigned>(options_.entries),
            &parameters);
        if (result < 0) throw systemError("io_uring_setup");
        ringFd_ = static_cast<int>(result);
        ringEntries_ = parameters.sq_entries;

        sqRingSize_ = parameters.sq_off.array +
            parameters.sq_entries * sizeof(unsigned);
        cqRingSize_ = parameters.cq_off.cqes +
            parameters.cq_entries * sizeof(io_uring_cqe);
        if ((parameters.features & IORING_FEAT_SINGLE_MMAP) != 0) {
            const auto mappingSize = std::max(sqRingSize_, cqRingSize_);
            sqRing_ = mapRing(IORING_OFF_SQ_RING, mappingSize);
            cqRing_ = sqRing_;
            sqRingSize_ = mappingSize;
            cqRingSize_ = mappingSize;
            singleRingMapping_ = true;
        } else {
            sqRing_ = mapRing(IORING_OFF_SQ_RING, sqRingSize_);
            cqRing_ = mapRing(IORING_OFF_CQ_RING, cqRingSize_);
        }
        sqesSize_ = parameters.sq_entries * sizeof(io_uring_sqe);
        sqesMapping_ = mapRing(IORING_OFF_SQES, sqesSize_);

        auto* sqBase = static_cast<std::byte*>(sqRing_);
        sqHead_ = reinterpret_cast<unsigned*>(sqBase + parameters.sq_off.head);
        sqTail_ = reinterpret_cast<unsigned*>(sqBase + parameters.sq_off.tail);
        sqMask_ = reinterpret_cast<unsigned*>(sqBase + parameters.sq_off.ring_mask);
        sqEntries_ = reinterpret_cast<unsigned*>(sqBase + parameters.sq_off.ring_entries);
        sqFlags_ = reinterpret_cast<unsigned*>(sqBase + parameters.sq_off.flags);
        sqArray_ = reinterpret_cast<unsigned*>(sqBase + parameters.sq_off.array);
        sqes_ = static_cast<io_uring_sqe*>(sqesMapping_);
        cachedSqTail_ = std::atomic_ref<unsigned>(*sqTail_).load(std::memory_order_relaxed);

        auto* cqBase = static_cast<std::byte*>(cqRing_);
        cqHead_ = reinterpret_cast<unsigned*>(cqBase + parameters.cq_off.head);
        cqTail_ = reinterpret_cast<unsigned*>(cqBase + parameters.cq_off.tail);
        cqMask_ = reinterpret_cast<unsigned*>(cqBase + parameters.cq_off.ring_mask);
        cqes_ = reinterpret_cast<io_uring_cqe*>(cqBase + parameters.cq_off.cqes);
    }

    void* mapRing(std::uint64_t offset, std::size_t size) {
        void* mapping = ::mmap(
            nullptr,
            size,
            PROT_READ | PROT_WRITE,
            MAP_SHARED | MAP_POPULATE,
            ringFd_,
            static_cast<off_t>(offset));
        if (mapping == MAP_FAILED) throw systemError("mmap(io_uring)");
        return mapping;
    }

    void probeRequiredOperations() {
        constexpr unsigned operationCount = 255;
        std::array<std::byte,
            sizeof(io_uring_probe) + operationCount * sizeof(io_uring_probe_op)> storage{};
        auto* probe = reinterpret_cast<io_uring_probe*>(storage.data());
        const auto result = ::syscall(
            __NR_io_uring_register,
            ringFd_,
            IORING_REGISTER_PROBE,
            probe,
            operationCount);
        if (result < 0) throw systemError("io_uring_register(PROBE)");
        for (const auto required : {
                 IORING_OP_ACCEPT,
                 IORING_OP_CONNECT,
                 IORING_OP_RECV,
                 IORING_OP_SEND,
                 IORING_OP_ASYNC_CANCEL,
             }) {
            bool supported = false;
            for (unsigned index = 0; index < probe->ops_len; ++index) {
                if (probe->ops[index].op == required &&
                    (probe->ops[index].flags & IO_URING_OP_SUPPORTED) != 0) {
                    supported = true;
                    break;
                }
            }
            if (!supported) {
                throw std::runtime_error("required one-shot io_uring opcode is unsupported");
            }
        }
    }

    void closeRing() noexcept {
        if (ringFd_ >= 0) {
            ::close(ringFd_);
            ringFd_ = -1;
        }
        if (sqesMapping_ != nullptr) {
            ::munmap(sqesMapping_, sqesSize_);
            sqesMapping_ = nullptr;
        }
        if (singleRingMapping_) {
            if (sqRing_ != nullptr) ::munmap(sqRing_, sqRingSize_);
        } else {
            if (sqRing_ != nullptr) ::munmap(sqRing_, sqRingSize_);
            if (cqRing_ != nullptr) ::munmap(cqRing_, cqRingSize_);
        }
        sqRing_ = nullptr;
        cqRing_ = nullptr;
    }

    IoUringSubmissionOutcome enqueue(
        IoUringOperationKind kind,
        gamenet::net::SocketFd socket,
        std::string_view sendPayload,
        std::size_t bytes,
        const gamenet::net::InetAddress* peer,
        std::shared_ptr<void> lease) {
        assertOwnerThread();
        if (phase_ == IoUringPhase::Quiescing) {
            return {.result = IoUringSubmissionResult::RejectedQuiescing};
        }
        if (phase_ == IoUringPhase::Shutdown) {
            return {.result = IoUringSubmissionResult::RejectedShutdown};
        }
        const bool payloadOperation =
            kind == IoUringOperationKind::Receive ||
            kind == IoUringOperationKind::Send;
        const bool connectOperation =
            kind == IoUringOperationKind::Connect;
        if (socket == gamenet::net::kInvalidSocket ||
            (payloadOperation && bytes == 0) ||
            (connectOperation &&
             (peer == nullptr ||
              (peer->family() != AF_INET && peer->family() != AF_INET6)))) {
            return {.result = IoUringSubmissionResult::RejectedInvalid};
        }
        if (bytes > options_.maxBytesPerOperation) {
            ++payloadRejections_;
            return {.result = IoUringSubmissionResult::PayloadTooLarge};
        }
        if (activeOperations_ + readyNotices_.size() >= options_.maxOperations) {
            ++operationLimitRejections_;
            return {.result = IoUringSubmissionResult::OperationLimit};
        }
        if (!hasSqSpace()) {
            ++sqFullRejections_;
            return {.result = IoUringSubmissionResult::SubmissionQueueFull};
        }

        // Reject over-budget payloads before allocating or copying. Charge
        // actual capacity below in case the allocator reserves more.
        if (ownedBytes_ > options_.maxOwnedBytes ||
            bytes > options_.maxOwnedBytes - ownedBytes_) {
            ++byteLimitRejections_;
            return {.result = IoUringSubmissionResult::ByteLimit};
        }
        std::vector<std::byte> storage;
        if (kind == IoUringOperationKind::Send) {
            const auto data = std::as_bytes(std::span(sendPayload));
            storage.assign(data.begin(), data.end());
        } else if (bytes != 0) {
            storage.resize(bytes);
        }
        const auto reservedBytes = storage.capacity();
        if (reservedBytes > options_.maxOwnedBytes - ownedBytes_) {
            ++byteLimitRejections_;
            return {.result = IoUringSubmissionResult::ByteLimit};
        }

        const auto slotIndex = findFreeSlot();
        if (!slotIndex.has_value()) {
            ++operationLimitRejections_;
            return {.result = IoUringSubmissionResult::OperationLimit};
        }
        auto& slot = slots_[*slotIndex];
        slot.generation = slot.generation == kMaximumGeneration
            ? 1U
            : slot.generation + 1U;
        if (slot.generation == 0) slot.generation = 1;
        slot.active = true;
        slot.noticePending = false;
        slot.submitted = false;
        slot.cancelQueued = false;
        slot.kind = kind;
        slot.socket = socket;
        slot.storage = std::move(storage);
        slot.lease = std::move(lease);
        slot.peer = {};
        slot.peerLength = connectOperation
            ? peer->getSockAddrLen()
            : sizeof(sockaddr_storage);
        if (connectOperation) {
            std::memcpy(
                &slot.peer,
                peer->getSockAddr(),
                static_cast<std::size_t>(slot.peerLength));
        }
        slot.reservedBytes = reservedBytes;
        const IoUringOperationIdentity identity{
            .slot = static_cast<std::uint32_t>(*slotIndex),
            .generation = slot.generation,
        };

        auto* sqe = reserveSqe();
        if (sqe == nullptr) {
            resetSlot(slot);
            ++sqFullRejections_;
            return {.result = IoUringSubmissionResult::SubmissionQueueFull};
        }
        freeSlotHead_ = slot.nextFree;
        sqe->fd = socket;
        sqe->user_data = encodeIdentity(identity, false);
        switch (kind) {
        case IoUringOperationKind::Accept:
            sqe->opcode = IORING_OP_ACCEPT;
            sqe->addr = reinterpret_cast<std::uint64_t>(&slot.peer);
            sqe->addr2 = reinterpret_cast<std::uint64_t>(&slot.peerLength);
            sqe->accept_flags = SOCK_NONBLOCK | SOCK_CLOEXEC;
            break;
        case IoUringOperationKind::Connect:
            sqe->opcode = IORING_OP_CONNECT;
            sqe->addr = reinterpret_cast<std::uint64_t>(&slot.peer);
            sqe->off = slot.peerLength;
            break;
        case IoUringOperationKind::Receive:
            sqe->opcode = IORING_OP_RECV;
            sqe->addr = reinterpret_cast<std::uint64_t>(slot.storage.data());
            sqe->len = static_cast<std::uint32_t>(slot.storage.size());
            sqe->msg_flags = 0;
            break;
        case IoUringOperationKind::Send:
            sqe->opcode = IORING_OP_SEND;
            sqe->addr = reinterpret_cast<std::uint64_t>(slot.storage.data());
            sqe->len = static_cast<std::uint32_t>(slot.storage.size());
            sqe->msg_flags = MSG_NOSIGNAL;
            break;
        }
        publishSqe(sqe);
        ownedBytes_ += reservedBytes;
        ++activeOperations_;
        maxActiveOperations_ = (std::max)(
            maxActiveOperations_, activeOperations_);
        maxOwnedBytes_ = (std::max)(maxOwnedBytes_, ownedBytes_);
        ++operationsAccepted_;
        return {
            .result = IoUringSubmissionResult::Accepted,
            .identity = identity,
        };
    }

    bool hasSqSpace() const noexcept {
        if (pendingSubmissions_.full()) return false;
        const auto head = std::atomic_ref<unsigned>(*sqHead_).load(
            std::memory_order_acquire);
        return cachedSqTail_ - head < *sqEntries_;
    }

    io_uring_sqe* reserveSqe() noexcept {
        if (!hasSqSpace()) return nullptr;
        const auto index = cachedSqTail_ & *sqMask_;
        auto* sqe = &sqes_[index];
        std::memset(sqe, 0, sizeof(*sqe));
        sqArray_[index] = index;
        return sqe;
    }

    void publishSqe(const io_uring_sqe* sqe) noexcept {
        pendingSubmissions_.push(sqe->user_data);
        ++cachedSqTail_;
        std::atomic_ref<unsigned>(*sqTail_).store(
            cachedSqTail_, std::memory_order_release);
    }

    IoUringFlushOutcome flushOnce() {
        if (pendingSubmissions_.empty()) return {};
        const auto requested = static_cast<unsigned>(pendingSubmissions_.size());
        long result = 0;
        for (unsigned attempt = 0; attempt < kMaxEnterAttempts; ++attempt) {
#ifdef GAMENET_TEST_IO_URING_SUBMIT
            result = submitForTesting(ringFd_, requested);
#else
            result = ::syscall(
                __NR_io_uring_enter,
                ringFd_,
                requested,
                0U,
                0U,
                nullptr,
                0U);
#endif
            if (result >= 0 || errno != EINTR) break;
        }
        if (result < 0) {
            return {
                .submitted = 0,
                .pending = pendingSubmissions_.size(),
                .nativeError = errno,
            };
        }
        const auto submitted = static_cast<std::size_t>(result);
        for (std::size_t index = 0; index < submitted; ++index) {
            const auto userData = pendingSubmissions_.pop();
            if (isCancelIdentity(userData)) {
                ++pendingCancelCompletions_;
            } else if (auto* slot = currentSlot(decodeIdentity(userData))) {
                slot->submitted = true;
            }
        }
        return {
            .submitted = submitted,
            .pending = pendingSubmissions_.size(),
            .nativeError = 0,
        };
    }

    void flushAllOrThrow() {
        while (!pendingSubmissions_.empty()) {
            const auto flushed = flushOnce();
            if (flushed.nativeError != 0) {
                throw systemError("io_uring_enter", flushed.nativeError);
            }
            if (flushed.submitted == 0) {
                throw systemError("io_uring_enter made no progress", EAGAIN);
            }
        }
    }

    void drainCompletionQueue(IoUringWaitProgress& progress) {
        auto head = std::atomic_ref<unsigned>(*cqHead_).load(std::memory_order_relaxed);
        const auto tail = std::atomic_ref<unsigned>(*cqTail_).load(std::memory_order_acquire);
        const auto available = static_cast<std::size_t>(tail - head);
        const auto count = std::min(available, options_.maxCompletionsPerWait);
        for (std::size_t index = 0; index < count; ++index, ++head) {
            const auto cqe = cqes_[head & *cqMask_];
            ++progress.completionQueueEntries;
            if (isCancelIdentity(cqe.user_data)) {
                if (pendingCancelCompletions_ != 0) {
                    --pendingCancelCompletions_;
                } else {
                    ++staleCqes_;
                    ++progress.staleCqes;
                }
                ++cancelCqes_;
                ++progress.internalCancelCqes;
                continue;
            }
            const auto identity = decodeIdentity(cqe.user_data);
            auto* slot = currentSlot(identity);
            if (slot == nullptr) {
                ++staleCqes_;
                ++progress.staleCqes;
                continue;
            }
            publishTerminal(identity, *slot, cqe.res);
            ++progress.terminalNotices;
        }
        std::atomic_ref<unsigned>(*cqHead_).store(head, std::memory_order_release);
        // Target and cancel CQEs can outnumber the mapped CQ. Refill the
        // newly freed space without submitting work or waiting for new I/O.
        if ((std::atomic_ref<unsigned>(*sqFlags_).load(std::memory_order_acquire) &
             IORING_SQ_CQ_OVERFLOW) != 0) {
            for (unsigned attempt = 0; attempt < kMaxEnterAttempts; ++attempt) {
                if (::syscall(__NR_io_uring_enter, ringFd_, 0U, 0U,
                              IORING_ENTER_GETEVENTS, nullptr, 0U) >= 0) break;
                if (errno != EINTR || attempt + 1 == kMaxEnterAttempts) {
                    throw systemError("io_uring_enter(CQ overflow)");
                }
            }
        }
        const auto remainingTail = std::atomic_ref<unsigned>(*cqTail_).load(
            std::memory_order_acquire);
        progress.budgetExhausted = remainingTail != head;
    }

    void publishTerminal(
        IoUringOperationIdentity identity,
        OperationSlot& slot,
        int result) {
        IoUringCompletionStatus status = IoUringCompletionStatus::Succeeded;
        int nativeError = 0;
        std::size_t transferred = 0;
        gamenet::net::SocketFd acceptedSocket = gamenet::net::kInvalidSocket;
        if (result < 0) {
            nativeError = -result;
            status = nativeError == ECANCELED
                ? IoUringCompletionStatus::Cancelled
                : IoUringCompletionStatus::Failed;
        } else if (slot.kind == IoUringOperationKind::Accept) {
            acceptedSocket = static_cast<gamenet::net::SocketFd>(result);
        } else {
            transferred = static_cast<std::size_t>(result);
            if (slot.kind == IoUringOperationKind::Receive) {
                slot.storage.resize(std::min(transferred, slot.storage.size()));
            }
        }
        if (status == IoUringCompletionStatus::Cancelled) {
            ++cancelledOperations_;
        }
        readyNotices_.push(IoUringCompletionNotice(
            identity,
            slot.kind,
            status,
            transferred,
            nativeError,
            acceptedSocket,
            std::move(slot.storage),
            std::move(slot.lease),
            slot.reservedBytes));
        maxReadyNotices_ = (std::max)(
            maxReadyNotices_, readyNotices_.size());
        slot.active = false;
        slot.noticePending = true;
        slot.submitted = false;
        slot.cancelQueued = false;
        slot.socket = gamenet::net::kInvalidSocket;
        slot.reservedBytes = 0;
        --activeOperations_;
        ++terminalNotices_;
    }

    void driveQuiesce() {
        if (phase_ != IoUringPhase::Quiescing) return;
        flushAllOrThrow();
        for (std::size_t index = 0; index < slots_.size(); ++index) {
            auto& slot = slots_[index];
            if (!slot.active || !slot.submitted || slot.cancelQueued) continue;
            const IoUringOperationIdentity identity{
                .slot = static_cast<std::uint32_t>(index),
                .generation = slot.generation,
            };
            auto result = cancel(identity);
            if (result == IoUringCancelResult::SubmissionQueueFull) {
                flushAllOrThrow();
                result = cancel(identity);
            }
            if (result != IoUringCancelResult::Accepted &&
                result != IoUringCancelResult::AlreadyRequested) {
                throw std::runtime_error("failed to enqueue io_uring final-drain cancellation");
            }
        }
        flushAllOrThrow();
    }

    std::optional<std::size_t> findFreeSlot() const noexcept {
        if (freeSlotHead_ < slots_.size()) return freeSlotHead_;
        return std::nullopt;
    }

    OperationSlot* currentSlot(IoUringOperationIdentity identity) noexcept {
        if (!identity.valid() || identity.slot >= slots_.size()) return nullptr;
        auto& slot = slots_[identity.slot];
        if (!slot.active || slot.generation != identity.generation) return nullptr;
        return &slot;
    }

    static void resetSlot(OperationSlot& slot) noexcept {
        slot.active = false;
        slot.noticePending = false;
        slot.submitted = false;
        slot.cancelQueued = false;
        slot.socket = gamenet::net::kInvalidSocket;
        slot.storage.clear();
        slot.lease.reset();
        slot.reservedBytes = 0;
    }

    gamenet::net::EventLoop* ownerLoop_;
    IoUringCompletionEngineOptions options_;
    std::vector<OperationSlot> slots_;
    std::uint32_t freeSlotHead_{};
    FixedQueue<std::uint64_t> pendingSubmissions_;
    FixedQueue<IoUringCompletionNotice> readyNotices_;
    IoUringPhase phase_{IoUringPhase::Running};

    int ringFd_{-1};
    std::size_t ringEntries_{};
    void* sqRing_{};
    void* cqRing_{};
    void* sqesMapping_{};
    std::size_t sqRingSize_{};
    std::size_t cqRingSize_{};
    std::size_t sqesSize_{};
    bool singleRingMapping_{};
    unsigned* sqHead_{};
    unsigned* sqTail_{};
    unsigned* sqMask_{};
    unsigned* sqEntries_{};
    unsigned* sqFlags_{};
    unsigned* sqArray_{};
    io_uring_sqe* sqes_{};
    unsigned cachedSqTail_{};
    unsigned* cqHead_{};
    unsigned* cqTail_{};
    unsigned* cqMask_{};
    io_uring_cqe* cqes_{};

    std::size_t activeOperations_{};
    std::size_t pendingCancelCompletions_{};
    std::size_t ownedBytes_{};
    std::size_t maxActiveOperations_{};
    std::size_t maxReadyNotices_{};
    std::size_t maxOwnedBytes_{};
    std::uint64_t operationsAccepted_{};
    std::uint64_t sqFullRejections_{};
    std::uint64_t operationLimitRejections_{};
    std::uint64_t payloadRejections_{};
    std::uint64_t byteLimitRejections_{};
    std::uint64_t cancelRequests_{};
    std::uint64_t cancelCqes_{};
    std::uint64_t terminalNotices_{};
    std::uint64_t cancelledOperations_{};
    std::uint64_t staleCqes_{};
    std::uint64_t shutdownTimeouts_{};
};

IoUringCompletionNotice::IoUringCompletionNotice() noexcept = default;

IoUringCompletionNotice::IoUringCompletionNotice(
    IoUringOperationIdentity identity,
    IoUringOperationKind kind,
    IoUringCompletionStatus status,
    std::size_t bytesTransferred,
    int nativeError,
    gamenet::net::SocketFd acceptedSocket,
    std::vector<std::byte> payload,
    std::shared_ptr<void> lease,
    std::size_t reservedBytes) noexcept
    : identity_(identity),
      kind_(kind),
      status_(status),
      bytesTransferred_(bytesTransferred),
      nativeError_(nativeError),
      acceptedSocket_(acceptedSocket),
      payload_(std::move(payload)),
      lease_(std::move(lease)),
      reservedBytes_(reservedBytes) {}

IoUringCompletionNotice::~IoUringCompletionNotice() {
    if (acceptedSocket_ != gamenet::net::kInvalidSocket) {
        ::close(acceptedSocket_);
    }
}

IoUringCompletionNotice::IoUringCompletionNotice(
    IoUringCompletionNotice&& other) noexcept
    : identity_(other.identity_),
      kind_(other.kind_),
      status_(other.status_),
      bytesTransferred_(other.bytesTransferred_),
      nativeError_(other.nativeError_),
      acceptedSocket_(std::exchange(
          other.acceptedSocket_, gamenet::net::kInvalidSocket)),
      payload_(std::move(other.payload_)),
      lease_(std::move(other.lease_)),
      reservedBytes_(std::exchange(other.reservedBytes_, 0)) {}

IoUringCompletionNotice& IoUringCompletionNotice::operator=(
    IoUringCompletionNotice&& other) noexcept {
    if (this == &other) return *this;
    if (acceptedSocket_ != gamenet::net::kInvalidSocket) {
        ::close(acceptedSocket_);
    }
    identity_ = other.identity_;
    kind_ = other.kind_;
    status_ = other.status_;
    bytesTransferred_ = other.bytesTransferred_;
    nativeError_ = other.nativeError_;
    acceptedSocket_ = std::exchange(
        other.acceptedSocket_, gamenet::net::kInvalidSocket);
    payload_ = std::move(other.payload_);
    lease_ = std::move(other.lease_);
    reservedBytes_ = std::exchange(other.reservedBytes_, 0);
    return *this;
}

IoUringOperationIdentity IoUringCompletionNotice::identity() const noexcept {
    return identity_;
}

IoUringOperationKind IoUringCompletionNotice::kind() const noexcept {
    return kind_;
}

IoUringCompletionStatus IoUringCompletionNotice::status() const noexcept {
    return status_;
}

std::size_t IoUringCompletionNotice::bytesTransferred() const noexcept {
    return bytesTransferred_;
}

int IoUringCompletionNotice::nativeError() const noexcept {
    return nativeError_;
}

std::string_view IoUringCompletionNotice::payload() const noexcept {
    return {
        reinterpret_cast<const char*>(payload_.data()),
        payload_.size(),
    };
}

gamenet::net::SocketFd IoUringCompletionNotice::acceptedSocket() const noexcept {
    return acceptedSocket_;
}

gamenet::net::SocketFd IoUringCompletionNotice::releaseAcceptedSocket() noexcept {
    return std::exchange(acceptedSocket_, gamenet::net::kInvalidSocket);
}

IoUringCompletionEngine::IoUringCompletionEngine(
    gamenet::net::EventLoop* ownerLoop,
    IoUringCompletionEngineOptions options)
    : impl_(std::make_unique<IoUringCompletionEngineImpl>(ownerLoop, options)) {}

IoUringCompletionEngine::~IoUringCompletionEngine() = default;

IoUringCompletionEngineOptions IoUringCompletionEngine::options() const noexcept {
    return impl_->options();
}

IoUringPhase IoUringCompletionEngine::phase() const noexcept {
    return impl_->phase();
}

IoUringCompletionEngineMetrics IoUringCompletionEngine::metrics() const noexcept {
    return impl_->metrics();
}

gamenet::net::SocketFd
IoUringCompletionEngine::completionDescriptor() const noexcept {
    return impl_->completionDescriptor();
}

IoUringSubmissionOutcome IoUringCompletionEngine::enqueueAccept(
    gamenet::net::SocketFd listenSocket,
    std::shared_ptr<void> lease) {
    return impl_->enqueueAccept(listenSocket, std::move(lease));
}

IoUringSubmissionOutcome IoUringCompletionEngine::enqueueConnect(
    gamenet::net::SocketFd socket,
    const gamenet::net::InetAddress& peer,
    std::shared_ptr<void> lease) {
    return impl_->enqueueConnect(socket, peer, std::move(lease));
}

IoUringSubmissionOutcome IoUringCompletionEngine::enqueueRecv(
    gamenet::net::SocketFd socket,
    std::size_t maximumBytes,
    std::shared_ptr<void> lease) {
    return impl_->enqueueRecv(socket, maximumBytes, std::move(lease));
}

IoUringSubmissionOutcome IoUringCompletionEngine::enqueueSend(
    gamenet::net::SocketFd socket,
    std::string_view payload,
    std::shared_ptr<void> lease) {
    return impl_->enqueueSend(socket, payload, std::move(lease));
}

IoUringFlushOutcome IoUringCompletionEngine::flush() {
    return impl_->flush();
}

IoUringCancelResult IoUringCompletionEngine::cancel(
    IoUringOperationIdentity identity) {
    return impl_->cancel(identity);
}

IoUringWaitProgress IoUringCompletionEngine::wait(
    std::chrono::milliseconds timeout) {
    return impl_->wait(timeout);
}

std::optional<IoUringCompletionNotice>
IoUringCompletionEngine::takeNextNotice() {
    return impl_->takeNextNotice();
}

void IoUringCompletionEngine::beginQuiesce() {
    impl_->beginQuiesce();
}

bool IoUringCompletionEngine::quiescent() const noexcept {
    return impl_->quiescent();
}

IoUringShutdownResult IoUringCompletionEngine::shutdown(
    std::chrono::milliseconds timeout) {
    return impl_->shutdown(timeout);
}

}  // namespace gamenet::experimental::io_uring
