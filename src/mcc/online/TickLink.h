#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>

// Unreliable packet protocol and resend window for Halo 1 lockstep ticks.
namespace MCC::Online::TickLink {
    constexpr uint32_t kMagic = 0x43544944;
    constexpr uint8_t kVersion = 4;
    constexpr int kGoneShift = 8;
    constexpr uint8_t kKindAck = 1;
    constexpr uint8_t kKindTicks = 2;
    constexpr uint8_t kAckReady = 1;
    constexpr int kSkipShift = 4; // the ack's flags from this bit on: how often "skip cutscene" was pressed, modulo 16
    constexpr uint8_t kTicksStarted = 1;
    constexpr uint8_t kTicksLeaving = 2;
    constexpr int kMaxPacket = 1196;
    constexpr int kTicksPerPacket = 5;
    constexpr int kMaxPlayers = 4;
    constexpr int kActionSize = 48;
    constexpr int kRecordSize = 108;
    constexpr int kWindow = 120;
    constexpr int kPacketsPerCall = 4;
    constexpr int kMaxClients = 4;
    constexpr int kCaughtUp = 32;
    constexpr int kMaxBehind = 64;
    constexpr uint64_t kResendMs = 500;
    constexpr uint64_t kIdleMs = 500;
    constexpr uint64_t kLeaveMs = 50;
    constexpr uint64_t kAckMs = 100;
    constexpr uint64_t kQuietMs = 1000;
    constexpr uint64_t kWaitSilentMs = 5000;
    constexpr uint64_t kStallMs = 1000;
    constexpr uint64_t kPeerTimeoutMs = 10000;
    constexpr uint64_t kMaxWaitMs = 10000;

    // Zero movement, buttons, trigger and flags so a quiet player stands still instead of walking on.
    inline void Rest(uint8_t* action) {
        if (!action)
            return;
        std::memset(action + 0, 0, sizeof(uint32_t));
        std::memset(action + 12, 0, sizeof(float) * 2);
        std::memset(action + 20, 0, sizeof(float));
        std::memset(action + 30, 0, sizeof(uint16_t));
    }

    // The first 108 bytes are the engine's record; "time" carries the simulation seed.
    struct Tick {
        uint8_t actions[96];       // players 0 and 1
        int32_t state;
        int32_t index;
        uint32_t seed;
        uint32_t mask;             // bits 0-3 which of `extra` are set; bits 8-11 players whose machine is gone
        uint8_t extra[2][48];      // players 2 and 3
    };

    // 52 bytes
    struct Input {
        uint8_t player;
        uint8_t pad[3];
        uint8_t action[48];
    };

    // client -> host, 24 bytes + inputs * sizeof(Input)
    struct Ack {
        uint32_t magic;
        uint8_t version;
        uint8_t kind;
        uint8_t client;
        uint8_t count;
        uint32_t nonce;
        int32_t next;
        uint32_t seq;
        uint8_t inputs;
        uint8_t flags;
        uint16_t backlog;
    };

    // host -> client, 16 bytes + ticks
    struct Header {
        uint32_t magic;
        uint8_t version;
        uint8_t kind;
        uint8_t ticks;
        uint8_t flags;
        uint32_t nonce;
        int32_t first;
    };

    static_assert(sizeof(Tick) == 208, "Tick must be 208 bytes");
    static_assert(offsetof(Tick, mask) == kRecordSize, "Tick extra fields must follow 108-byte record");
    static_assert(sizeof(Input) == 52, "Input must be 52 bytes");
    static_assert(sizeof(Ack) == 24, "Ack must be 24 bytes");
    static_assert(sizeof(Header) == 16, "Header must be 16 bytes");
    static_assert(sizeof(Header) + kTicksPerPacket * sizeof(Tick) <= kMaxPacket,
                  "Full tick packet must fit kMaxPacket");
    static_assert(sizeof(Ack) + kMaxPlayers * sizeof(Input) <= kMaxPacket,
                  "Full ack packet must fit kMaxPacket");

    class Host {
    public:
        struct Peer {
            uint64_t id = 0;
            uint32_t nonce = 0;
            uint32_t seq = 0;
            int next = 0;
            int cursor = 0;
            uint64_t heard = 0;
            uint64_t progress = 0;
            uint64_t sent = 0;
            bool connected = false;
            bool has_sent = false;
            bool ready = false;
            uint8_t skips = 0;
            int backlog = 0;
            bool follows = false;
            bool waiting = false;
            uint64_t wait_since = 0;
            int wait_pos = 0;
        };

        void Reset() {
            ticks_.clear();
            first_ = 0;
            last_ = 0;
            has_clock_ = false;
            for (Peer& p : peers_)
                p = Peer{};
            for (ActionSlot& slot : actions_)
                slot = ActionSlot{};
            repairing_ = 0;
            skip_ = false;
        }

        // Whether a client pressed "skip cutscene" since the last call.
        bool TakeSkip() {
            bool was = skip_;
            skip_ = false;
            return was;
        }

        // Clients that stand still because they are fetching the host's world: a bit per client, set every frame.
        void SetRepairing(uint32_t clients) { repairing_ = clients; }

        // Shift peer timers forward when this machine itself stood still, so peers are not blamed for it. All but
        // kStallMs of it: on a machine that is slow all the time a silent peer must still run out of time.
        void Advance(uint64_t now) {
            if (has_clock_ && now > last_ && now - last_ > kStallMs) {
                uint64_t gap = now - last_ - kStallMs;
                for (Peer& p : peers_) {
                    if (!p.connected)
                        continue;
                    p.heard = (p.heard >= now || now - p.heard <= gap) ? now : p.heard + gap;
                    p.progress = (p.progress >= now || now - p.progress <= gap) ? now : p.progress + gap;
                    if (p.waiting) {
                        p.wait_since = (p.wait_since >= now || now - p.wait_since <= gap)
                                           ? now
                                           : p.wait_since + gap;
                    }
                }
            }
            last_ = now;
            has_clock_ = true;
        }

        bool Here(int client, uint64_t now) const {
            if (client < 0 || client >= kMaxClients)
                return false;
            const Peer& p = peers_[client];
            if (!p.connected)
                return false;
            return now < p.heard || now - p.heard <= kPeerTimeoutMs;
        }

        bool Silent(uint64_t now) const {
            for (const Peer& p : peers_) {
                if (p.connected && now >= p.heard && now - p.heard >= kWaitSilentMs)
                    return true;
            }
            return false;
        }

        bool Quiet(int player, uint64_t now) const {
            if (player < 0 || player >= kMaxPlayers)
                return false;
            const ActionSlot& slot = actions_[player];
            if (!slot.set || slot.client < 0 || slot.client >= kMaxClients)
                return false;
            const Peer& p = peers_[slot.client];
            if (!p.connected)
                return false;
            if (repairing_ & (1u << slot.client)) // its player sees a frozen picture
                return true;
            return now >= p.heard && now - p.heard > kQuietMs;
        }

        // First tick sets first index; any gap resets the stream and returns false.
        bool Push(const Tick& tick) {
            if (ticks_.empty()) {
                first_ = tick.index;
                ticks_.push_back(tick);
                return true;
            }
            if (tick.index != end()) {
                Reset();
                first_ = tick.index;
                ticks_.push_back(tick);
                return false;
            }
            ticks_.push_back(tick);
            return true;
        }

        bool OnAck(uint64_t from, const void* data, size_t size, int count, uint64_t now,
                   uint32_t allowed = 0xE) {
            if (!data || size < sizeof(Ack))
                return false;

            Ack ack{};
            std::memcpy(&ack, data, sizeof(ack));
            if (ack.magic != kMagic || ack.version != kVersion || ack.kind != kKindAck)
                return false;
            if (ack.client < 1 || ack.client >= kMaxClients || ack.client >= count ||
                ack.count != count)
                return false;
            if (ack.inputs > kMaxPlayers ||
                size != sizeof(Ack) + static_cast<size_t>(ack.inputs) * sizeof(Input))
                return false;

            // Validate every entry before changing any state.
            const auto* bytes = static_cast<const uint8_t*>(data);
            Input list[kMaxPlayers]{};
            for (uint8_t i = 0; i < ack.inputs; ++i) {
                std::memcpy(&list[i], bytes + sizeof(Ack) + static_cast<size_t>(i) * sizeof(Input),
                            sizeof(Input));
                if (list[i].player == 0 || list[i].player >= count ||
                    list[i].player >= kMaxPlayers ||
                    (allowed & (1u << list[i].player)) == 0)
                    return false;
            }

            Peer& p = peers_[ack.client];
            // A new game on the client, or another machine. A late ack of its previous game lands here too; its next ack repairs that.
            if (!p.connected || ack.nonce != p.nonce || from != p.id) {
                p.id = from;
                p.nonce = ack.nonce;
                p.seq = ack.seq;
                p.next = ack.next;
                p.cursor = ack.next;
                p.heard = now;
                p.progress = now;
                p.has_sent = false;
                p.connected = true;
                p.ready = (ack.flags & kAckReady) != 0;
                p.skips = static_cast<uint8_t>((ack.flags >> kSkipShift) & 0x0F);
                p.backlog = ack.backlog;
                p.follows = false;
                p.waiting = false;
                p.wait_since = 0;
                p.wait_pos = 0;
                ApplyActions(ack.client, list, ack.inputs);
                return true;
            }

            p.heard = now;
            if (ack.next > p.next && ack.next <= end()) {
                p.next = ack.next;
                p.progress = now;
            }
            // Wrap-safe sequence check so overtaken packets cannot restore an older action or flag.
            if (static_cast<int32_t>(ack.seq - p.seq) > 0) {
                p.seq = ack.seq;
                p.ready = (ack.flags & kAckReady) != 0;
                uint8_t skips = static_cast<uint8_t>((ack.flags >> kSkipShift) & 0x0F);
                if (skips != p.skips) {
                    p.skips = skips;
                    skip_ = true;
                }
                p.backlog = ack.backlog;
                ApplyActions(ack.client, list, ack.inputs);
            }
            return true;
        }

        const uint8_t* Action(int player, uint64_t now) const {
            if (player < 0 || player >= kMaxPlayers)
                return nullptr;
            const ActionSlot& slot = actions_[player];
            if (!slot.set || slot.client < 0 || slot.client >= kMaxClients)
                return nullptr;
            const Peer& p = peers_[slot.client];
            if (!p.connected)
                return nullptr;
            if (now >= p.heard && now - p.heard > kPeerTimeoutMs)
                return nullptr;
            return slot.bytes;
        }

        int ReadyCount(uint64_t now) const {
            int count = 0;
            for (const Peer& p : peers_) {
                if (!p.connected)
                    continue;
                if (now >= p.heard && now - p.heard > kPeerTimeoutMs)
                    continue;
                if (p.ready)
                    ++count;
            }
            return count;
        }

        bool ShouldWait(uint64_t now) {
            bool wait = false;
            int stream_end = end();
            auto playing = [&](const Peer& p) {
                return p.connected && p.ready && !(now >= p.heard && now - p.heard > kWaitSilentMs);
            };
            // A repair takes many seconds on a slow upload, and the others don't stand still for it. Only when nobody
            // else is left: then the host waits as for anybody, which also leaves the whole line to the repair.
            uint32_t others = 0;
            for (int c = 0; c < kMaxClients; ++c) {
                if (playing(peers_[c]))
                    others |= (1u << c) & ~repairing_;
            }
            const uint32_t skip = others != 0 ? repairing_ : 0;
            for (int c = 0; c < kMaxClients; ++c) {
                Peer& p = peers_[c];
                if (!playing(p) || (skip & (1u << c)) != 0) {
                    p.follows = false;
                    p.waiting = false;
                    continue;
                }

                int pos = p.next - p.backlog;
                int behind = stream_end - pos;
                if (!p.follows) {
                    if (behind < kCaughtUp) {
                        p.follows = true;
                    } else {
                        p.waiting = false;
                        continue;
                    }
                }

                if (behind < kMaxBehind) {
                    p.waiting = false;
                    continue;
                }

                if (!p.waiting || pos > p.wait_pos) {
                    p.waiting = true;
                    p.wait_since = now;
                    p.wait_pos = pos;
                    wait = true;
                } else if (now >= p.wait_since && now - p.wait_since >= kMaxWaitMs) {
                    // Stop waiting on a stalled peer until it catches up again.
                    p.follows = false;
                    p.waiting = false;
                } else {
                    wait = true;
                }
            }
            return wait;
        }

        template<class Send>
        void Service(uint64_t now, bool started, bool leaving, Send&& send) {
            int stream_end = end();
            uint8_t flags = static_cast<uint8_t>((started ? kTicksStarted : 0) |
                                                 (leaving ? kTicksLeaving : 0));
            uint64_t idle_ms = leaving ? kLeaveMs : kIdleMs;
            for (Peer& p : peers_) {
                if (!p.connected)
                    continue;
                if (now >= p.heard && now - p.heard > kPeerTimeoutMs)
                    continue;

                bool sent_now = false;
                if (!ticks_.empty() && p.next >= first_ && p.next <= stream_end) {
                    if (p.cursor < p.next)
                        p.cursor = p.next;
                    if (p.cursor > p.next && now >= p.progress &&
                        now - p.progress >= kResendMs) {
                        p.cursor = p.next;
                        p.progress = now;
                    }

                    int limit = (std::min)(stream_end, p.next + kWindow);
                    for (int n = 0; n < kPacketsPerCall && p.cursor < limit; ++n) {
                        // Restart timer when leaving idle so the first tick is not resent immediately.
                        bool was_idle = (p.cursor == p.next);
                        int last = (std::min)(p.cursor + kTicksPerPacket, limit);
                        int first = (std::max)(p.next, last - kTicksPerPacket);
                        int count = last - first;

                        uint8_t buf[sizeof(Header) + kTicksPerPacket * sizeof(Tick)];
                        Header h{};
                        h.magic = kMagic;
                        h.version = kVersion;
                        h.kind = kKindTicks;
                        h.ticks = static_cast<uint8_t>(count);
                        h.flags = flags;
                        h.nonce = p.nonce;
                        h.first = first;
                        std::memcpy(buf, &h, sizeof(h));

                        size_t base = static_cast<size_t>(first - first_);
                        for (int i = 0; i < count; ++i) {
                            std::memcpy(buf + sizeof(h) + static_cast<size_t>(i) * sizeof(Tick),
                                        &ticks_[base + static_cast<size_t>(i)], sizeof(Tick));
                        }

                        send(p.id, buf, static_cast<int>(sizeof(h) + static_cast<size_t>(count) * sizeof(Tick)));
                        if (was_idle)
                            p.progress = now;
                        p.cursor = last;
                        p.sent = now;
                        p.has_sent = true;
                        sent_now = true;
                    }
                }

                if (!sent_now && (!p.has_sent || (now >= p.sent && now - p.sent >= idle_ms))) {
                    Header h{};
                    h.magic = kMagic;
                    h.version = kVersion;
                    h.kind = kKindTicks;
                    h.ticks = 0;
                    h.flags = flags;
                    h.nonce = p.nonce;
                    h.first = p.next;
                    send(p.id, &h, static_cast<int>(sizeof(h)));
                    p.sent = now;
                    p.has_sent = true;
                }
            }
        }

        int end() const {
            return first_ + static_cast<int>(ticks_.size());
        }

        const Peer& peer(int client) const {
            static const Peer empty{};
            if (client < 0 || client >= kMaxClients)
                return empty;
            return peers_[client];
        }

    private:
        struct ActionSlot {
            uint8_t bytes[kActionSize]{};
            int client = -1;
            bool set = false;
        };

        void ApplyActions(int client, const Input* list, uint8_t count) {
            for (ActionSlot& slot : actions_) {
                if (slot.client == client)
                    slot = ActionSlot{};
            }
            for (uint8_t i = 0; i < count; ++i) {
                ActionSlot& slot = actions_[list[i].player];
                slot.client = client;
                slot.set = true;
                std::memcpy(slot.bytes, list[i].action, kActionSize);
            }
        }

        std::deque<Tick> ticks_;
        int first_ = 0;
        uint64_t last_ = 0;
        bool has_clock_ = false;
        Peer peers_[kMaxClients]{};
        ActionSlot actions_[kMaxPlayers]{};
        uint32_t repairing_ = 0;
        bool skip_ = false;
    };

    class Client {
    public:
        void Reset(uint32_t nonce, int next) {
            queue_.clear();
            early_.clear();
            for (LocalAction& slot : actions_)
                slot = LocalAction{};
            nonce_ = nonce;
            next_ = next;
            seq_ = 0;
            started_ = false;
            leaving_ = false;
            ready_ = false;
            heard_ = 0;
            sent_ = 0;
            has_sent_ = false;
            dirty_ = false;
            action_dirty_ = false;
            skips_ = 0;
        }

        void PressSkip() {
            skips_ = static_cast<uint8_t>((skips_ + 1) & 0x0F);
            action_dirty_ = true;
        }

        void SetAction(int player, const void* action) {
            if (!action || player < 1 || player >= kMaxPlayers)
                return;
            LocalAction& slot = actions_[player];
            if (slot.set && std::memcmp(slot.bytes, action, kActionSize) == 0)
                return;
            std::memcpy(slot.bytes, action, kActionSize);
            slot.set = true;
            action_dirty_ = true;
        }

        bool OnTicks(const void* data, size_t size, uint64_t now) {
            if (!data || size < sizeof(Header))
                return false;

            Header h{};
            std::memcpy(&h, data, sizeof(h));
            if (h.magic != kMagic || h.version != kVersion || h.kind != kKindTicks ||
                h.nonce != nonce_ || h.ticks > kTicksPerPacket || h.first > INT32_MAX - kTicksPerPacket ||
                size != sizeof(Header) + static_cast<size_t>(h.ticks) * sizeof(Tick))
                return false;

            started_ = (h.flags & kTicksStarted) != 0;
            if (h.flags & kTicksLeaving)
                leaving_ = true;
            heard_ = now;

            const auto* bytes = static_cast<const uint8_t*>(data);
            for (int i = 0; i < h.ticks; ++i) {
                Tick tick{};
                std::memcpy(&tick, bytes + sizeof(Header) + static_cast<size_t>(i) * sizeof(Tick),
                            sizeof(tick));
                // Packets overtake each other all the time on a real link, so ticks ahead of the next one are kept, not dropped.
                if (tick.index == h.first + i && tick.index >= next_ && tick.index - next_ < kWindow)
                    early_.emplace(tick.index, tick);
            }
            while (!early_.empty() && early_.begin()->first == next_) {
                queue_.push_back(early_.begin()->second);
                early_.erase(early_.begin());
                ++next_;
                dirty_ = true;
            }
            return true;
        }

        bool Pop(Tick& out) {
            if (queue_.empty())
                return false;
            out = queue_.front();
            queue_.pop_front();
            return true;
        }

        template<class Send>
        void Service(uint64_t now, int client, int count, bool ready, Send&& send) {
            bool tick_due = dirty_;
            // The clock behind `now` steps in ~16 ms increments, capping input and ready updates to ~64 packets/s.
            bool change_due = (action_dirty_ || ready != ready_) && (!has_sent_ || now != sent_);
            bool timer_due = !has_sent_ || (now >= sent_ && now - sent_ >= kAckMs);
            if (!tick_due && !change_due && !timer_due)
                return;

            uint8_t buf[sizeof(Ack) + kMaxPlayers * sizeof(Input)];
            uint8_t input_count = 0;
            for (int player = 1; player < kMaxPlayers; ++player) {
                if (!actions_[player].set)
                    continue;
                Input in{};
                in.player = static_cast<uint8_t>(player);
                std::memcpy(in.action, actions_[player].bytes, kActionSize);
                std::memcpy(buf + sizeof(Ack) + static_cast<size_t>(input_count) * sizeof(Input),
                            &in, sizeof(in));
                ++input_count;
            }

            Ack ack{};
            ack.magic = kMagic;
            ack.version = kVersion;
            ack.kind = kKindAck;
            ack.client = static_cast<uint8_t>(client);
            ack.count = static_cast<uint8_t>(count);
            ack.nonce = nonce_;
            ack.next = next_;
            ack.seq = ++seq_;
            ack.inputs = input_count;
            ack.flags = static_cast<uint8_t>((ready ? kAckReady : 0) | (skips_ << kSkipShift));
            ack.backlog = static_cast<uint16_t>((std::min)(queue_.size(), size_t{65535}));
            std::memcpy(buf, &ack, sizeof(ack));
            send(buf, static_cast<int>(sizeof(Ack) + static_cast<size_t>(input_count) * sizeof(Input)));

            ready_ = ready;
            dirty_ = false;
            action_dirty_ = false;
            sent_ = now;
            has_sent_ = true;
        }

        bool started() const { return started_; }
        bool leaving() const { return leaving_; }
        int next() const { return next_; }
        size_t waiting() const { return queue_.size(); }
        uint64_t heard() const { return heard_; }

    private:
        struct LocalAction {
            uint8_t bytes[kActionSize]{};
            bool set = false;
        };

        std::deque<Tick> queue_;
        std::map<int, Tick> early_;
        LocalAction actions_[kMaxPlayers]{};
        uint32_t nonce_ = 0;
        int next_ = 0;
        uint32_t seq_ = 0;
        bool started_ = false;
        bool leaving_ = false;
        bool ready_ = false;
        uint64_t heard_ = 0;
        uint64_t sent_ = 0;
        bool has_sent_ = false;
        bool dirty_ = false;
        bool action_dirty_ = false;
        uint8_t skips_ = 0;
    };
}
