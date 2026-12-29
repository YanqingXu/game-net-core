// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "Client.h"

namespace gateway {

// C owns one logical player's slots. The role labels in the log and payload
// are evidence, never the authority for selecting a pending request.
class SessionInbox {
    struct Key {
        char instance;
        unsigned epoch, login, seq;
        bool operator==(const Key&) const = default;
    };
    struct Slot {
        Key key;
        char role;
        net::TimerId timer;
        std::weak_ptr<int> capture;
        std::string expected;
    };
    struct Event {
        Key key;
        char role;
        std::string reply;  // empty for an actual timer expiration
        std::shared_ptr<int> witness;
    };
    struct Inbox {
        std::optional<Event> reply, expiry;
    };

public:
    explicit SessionInbox(net::EventLoop& owner) : owner_(owner) { owner_.assertInLoopThread(); }
    enum class Delivery { Late, Current, UpstreamDrop, LateTimeoutOnly };

    void submit(Client& client, char role, unsigned seq, Delivery delivery) {
        owner_.assertInLoopThread();
        const Key key{client.instance(), client.epoch(), client.login(), seq};
        GW_CHECK(key.login && slots_.size() < 3 && !slots_.contains(seq));
        const auto payload = std::string(role == 'B' && seq == 2 ? "HOLD " : "ECHO ") + role + "/" + std::to_string(seq);
        auto capture = std::make_shared<int>(0);
        const bool expire = delivery == Delivery::Late || delivery == Delivery::LateTimeoutOnly;
        const auto timer = owner_.tryRunAfter(expire ? 1ms : 5s,
            [this, key, role, capture, expire] {
                owner_.assertInLoopThread();
                GW_CHECK(expire && slots_.at(key.seq).key == key);
                hold(key, role, {});
            });
        GW_CHECK(timer.result == PostResult::Accepted && timer.timerId.valid());
        slots_.emplace(seq, Slot{key, role, timer.timerId, capture, "REPLY " + payload});
        if (delivery == Delivery::UpstreamDrop || delivery == Delivery::LateTimeoutOnly) {
            client.submitOnly(payload);
        } else {
            client.onDecoded([this, key, role](std::string reply) {
                GW_CHECK(slots_.at(key.seq).key == key && slots_.at(key.seq).expected == reply);
                hold(key, role, std::move(reply));
            });
            client.expect("REPLY " + payload);
            client.send(payload);
        }
        ++accepted_;
    }

    bool ready(char role, unsigned seq, Delivery how) const {
        owner_.assertInLoopThread();
        const auto it = events_.find({role, seq});
        const bool expired = how != Delivery::Current;
        return it != events_.end() && it->second.reply.has_value() == (how != Delivery::LateTimeoutOnly) &&
               it->second.expiry.has_value() == expired && slots_.at(seq).capture.expired() == expired;
    }

    void revoke(char role, unsigned count) {
        owner_.assertInLoopThread();
        GW_CHECK(slots_.size() == count);
        for (const auto& [seq, slot] : slots_) {
            GW_CHECK(slot.role == role);
            if (!slot.capture.expired()) GW_CHECK(owner_.tryCancel(slot.timer) == PostResult::Accepted);
            GW_CHECK(slot.capture.expired());
            record("revoked", role, slot.key, role == 'R' ? "offline" : "superseded");
            ++revoked_;
        }
        slots_.clear();
    }

    void replay(char role, bool timeoutOnly = false) {
        owner_.assertInLoopThread();
        GW_CHECK(slots_.size() == 1);
        const auto& [seq, current] = *slots_.begin();
        auto group = events_.extract({role, seq});
        GW_CHECK(group);
        auto& held = group.mapped();
        GW_CHECK(held.expiry && held.reply.has_value() != timeoutOnly);
        GW_CHECK(!held.reply || held.reply->key == held.expiry->key);
        GW_CHECK(current.key != held.expiry->key && !current.capture.expired());
        const auto witness = current.capture;
        GW_CHECK(!consume(*held.expiry));
        if (held.reply) GW_CHECK(!consume(*held.reply));
        GW_CHECK(slots_.size() == 1 && !witness.expired() && slots_.at(seq).capture.lock() == witness.lock());
    }

    void settle(char role) {
        owner_.assertInLoopThread();
        GW_CHECK(slots_.size() == 1);
        const auto seq = slots_.begin()->first;
        GW_CHECK(ready(role, seq, Delivery::Current));
        auto group = events_.extract({role, seq});
        GW_CHECK(consume(*group.mapped().reply) && slots_.empty());
    }

    void check() const {
        owner_.assertInLoopThread();
        GW_CHECK(events_.empty() && slots_.empty() && accepted_ == 11 && matched_ == 3);
        GW_CHECK(revoked_ == 8 && accepted_ == matched_ + revoked_ && stale_ == 9);
        GW_CHECK(witnesses_.size() == 12);
        for (const auto& weak : witnesses_) GW_CHECK(weak.expired());
        std::printf("cr3 ledger accepted=11 matched=3 superseded=7 offline=1 stale=9 pending=0 captures=0\n");
    }

private:
    static void record(const char* stage, char role, const Key& key, const char* kind) {
        std::printf("cr3 %s role=%c client=%c epoch=%u login=%u seq=%u kind=%s\n",
                    stage, role, key.instance, key.epoch, key.login, key.seq, kind);
    }

    void hold(Key key, char role, std::string reply) {
        owner_.assertInLoopThread();
        auto& group = events_[{role, key.seq}];
        GW_CHECK(events_.size() <= 3 && witnesses_.size() < 12);
        const bool timeout = reply.empty();
        auto& target = timeout ? group.expiry : group.reply;
        GW_CHECK(!target);
        target.emplace(Event{key, role, std::move(reply), std::make_shared<int>(0)});
        witnesses_.emplace_back(target->witness);
        record(timeout ? "expired" : "deferred", role, key, timeout ? "timeout" : "reply");
    }

    bool consume(const Event& event) {
        auto found = slots_.find(event.key.seq);
        if (found == slots_.end() || found->second.key != event.key) {
            record("stale", event.role, event.key, event.reply.empty() ? "timeout" : "reply");
            ++stale_;
            return false;
        }
        const auto& current = found->second;
        GW_CHECK(current.expected == event.reply && !current.capture.expired());
        GW_CHECK(owner_.tryCancel(current.timer) == PostResult::Accepted && current.capture.expired());
        slots_.erase(found);
        ++matched_;
        record("settled", event.role, event.key, "reply");
        return true;
    }

    net::EventLoop& owner_;
    std::map<unsigned, Slot> slots_;
    std::map<std::pair<char, unsigned>, Inbox> events_;
    std::vector<std::weak_ptr<int>> witnesses_;
    unsigned accepted_{}, matched_{}, revoked_{}, stale_{};
};

}  // namespace gateway
