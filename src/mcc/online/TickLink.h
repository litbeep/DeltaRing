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
    constexpr uint8_t kVersion = 7;
    constexpr int kGoneShift = 16;
    constexpr uint8_t kKindAck = 1;
    constexpr uint8_t kKindTicks = 2;
    constexpr uint8_t kAckReady = 1;
    constexpr int kSkipShift = 4; // the ack's flags from this bit on: how often "skip cutscene" was pressed, modulo 16
    constexpr uint8_t kTicksStarted = 1;
    constexpr uint8_t kTicksLeaving = 2;
    constexpr int kMaxPacket = 1196;
    constexpr int kTicksPerPacket = 5;
    constexpr int kMaxPlayers = 16;
    constexpr int kActionSize = 48;
    constexpr int kRecordSize = 108;
    constexpr int kWindow = 120;
    constexpr int kPacketsPerCall = 4;
    constexpr int kMaxClients = 8;
    constexpr int kCaughtUp = 32;
    constexpr int kMaxBehind = 64;
    constexpr uint64_t kResendMs = 500;
    constexpr uint64_t kMinResendMs = 100;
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
        uint32_t mask;             // bits 0-15 which of `extra` are set; bits 16-31 players whose machine is gone
        uint8_t extra[14][48];     // players 2-15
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

    static_assert(sizeof(Tick) == 784, "Tick must be 784 bytes");
    static_assert(sizeof(Tick) % 8 == 0, "Tick must be a multiple of 8 bytes");
    static_assert(offsetof(Tick, mask) == kRecordSize, "Tick extra fields must follow 108-byte record");
    static_assert(sizeof(Input) == 52, "Input must be 52 bytes");
    static_assert(sizeof(Ack) == 24, "Ack must be 24 bytes");
    static_assert(sizeof(Header) == 16, "Header must be 16 bytes");

    constexpr size_t kGroups = sizeof(Tick) / 8;
    constexpr size_t kGroupBytes = (kGroups + 7) / 8;
    constexpr size_t kMaxEncodedTick = kGroupBytes + kGroups + sizeof(Tick);
    static_assert(kMaxEncodedTick == 895, "Max encoded tick must be 895 bytes");
    static_assert(sizeof(Header) + kMaxEncodedTick <= kMaxPacket,
                  "One worst-case encoded tick must fit kMaxPacket");
    static_assert(sizeof(Ack) + kMaxPlayers * sizeof(Input) <= kMaxPacket,
                  "Full ack packet must fit kMaxPacket");

    // XOR-encode tick against prev (or zeros) with index ignored. Returns bytes written, or 0 if room is too small.
    inline size_t EncodeTick(const Tick& tick, const Tick* prev, uint8_t* out, size_t room) {
        if (!out || room < kGroupBytes)
            return 0;

        uint8_t cur[sizeof(Tick)];
        uint8_t base[sizeof(Tick)]{};
        std::memcpy(cur, &tick, sizeof(Tick));
        std::memset(cur + offsetof(Tick, index), 0, sizeof(tick.index));
        if (prev) {
            std::memcpy(base, prev, sizeof(Tick));
            std::memset(base + offsetof(Tick, index), 0, sizeof(prev->index));
        }

        std::memset(out, 0, kGroupBytes);
        size_t pos = kGroupBytes;
        for (size_t g = 0; g < kGroups; ++g) {
            uint8_t mask = 0;
            uint8_t vals[8];
            size_t count = 0;
            const size_t off = g * 8;
            for (size_t b = 0; b < 8; ++b) {
                uint8_t diff = static_cast<uint8_t>(cur[off + b] ^ base[off + b]);
                if (diff != 0) {
                    mask |= static_cast<uint8_t>(1u << b);
                    vals[count++] = diff;
                }
            }
            if (mask != 0) {
                if (pos + 1 + count > room)
                    return 0;
                out[g / 8] |= static_cast<uint8_t>(1u << (g % 8));
                out[pos++] = mask;
                std::memcpy(out + pos, vals, count);
                pos += count;
            }
        }
        return pos;
    }

    // Decode one tick XOR'd against prev (or zeros) and restore index. Returns bytes consumed, or 0 if malformed.
    inline size_t DecodeTick(const uint8_t* in, size_t size, const Tick* prev, int index, Tick& out) {
        if (!in || size < kGroupBytes)
            return 0;

        // Reject unused trailing bits in the group bitmap.
        constexpr size_t kTailBits = kGroups % 8;
        if constexpr (kTailBits != 0) {
            const uint8_t unused = static_cast<uint8_t>(~((1u << kTailBits) - 1u));
            if ((in[kGroupBytes - 1] & unused) != 0)
                return 0;
        }

        uint8_t buf[sizeof(Tick)]{};
        if (prev) {
            std::memcpy(buf, prev, sizeof(Tick));
            std::memset(buf + offsetof(Tick, index), 0, sizeof(prev->index));
        }

        size_t pos = kGroupBytes;
        for (size_t g = 0; g < kGroups; ++g) {
            if ((in[g / 8] & (1u << (g % 8))) == 0)
                continue;
            if (pos >= size)
                return 0;
            uint8_t mask = in[pos++];
            if (mask == 0)
                return 0;
            const size_t off = g * 8;
            for (size_t b = 0; b < 8; ++b) {
                if ((mask & (1u << b)) == 0)
                    continue;
                if (pos >= size)
                    return 0;
                buf[off + b] ^= in[pos++];
            }
        }

        std::memcpy(&out, buf, sizeof(Tick));
        out.index = index;
        return pos;
    }

    // Encode 1..kTicksPerPacket ticks back to back. Returns total bytes written, or 0 if they do not fit.
    inline size_t EncodeTicks(const Tick* const* ticks, int count, uint8_t* out, size_t room) {
        if (!ticks || !out || count <= 0 || count > kTicksPerPacket)
            return 0;
        size_t pos = 0;
        const Tick* prev = nullptr;
        for (int i = 0; i < count; ++i) {
            if (!ticks[i])
                return 0;
            size_t n = EncodeTick(*ticks[i], prev, out + pos, room - pos);
            if (n == 0)
                return 0;
            pos += n;
            prev = ticks[i];
        }
        return pos;
    }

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
            uint64_t srtt = 0;
            uint64_t rttvar = 0;
            bool has_rtt = false;
            uint64_t resend = kResendMs;
            int probe = -1;
            uint64_t probe_at = 0;
            int high = 0;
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
                    if (p.probe >= 0) {
                        p.probe_at = (p.probe_at >= now || now - p.probe_at <= gap)
                                         ? now
                                         : p.probe_at + gap;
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
                   uint32_t allowed = 0xFFFE) {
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
                p.srtt = 0;
                p.rttvar = 0;
                p.has_rtt = false;
                p.resend = kResendMs;
                p.probe = -1;
                p.probe_at = 0;
                p.high = ack.next;
                ApplyActions(ack.client, list, ack.inputs);
                return true;
            }

            p.heard = now;
            if (p.probe >= 0 && ack.next > p.probe && ack.next <= end()) {
                uint64_t s = now >= p.probe_at ? now - p.probe_at : 0;
                if (!p.has_rtt) {
                    p.srtt = s;
                    p.rttvar = s / 2;
                    p.has_rtt = true;
                } else {
                    uint64_t diff = p.srtt > s ? p.srtt - s : s - p.srtt;
                    p.rttvar = (3 * p.rttvar + diff) / 4;
                    p.srtt = (7 * p.srtt + s) / 8;
                }
                p.probe = -1;
            }
            if (ack.next > p.next && ack.next <= end()) {
                p.next = ack.next;
                p.progress = now;
                if (p.has_rtt) {
                    uint64_t rto = p.srtt + (std::max)(4 * p.rttvar, uint64_t{50});
                    p.resend = (std::min)((std::max)(rto, kMinResendMs), kResendMs);
                } else {
                    p.resend = kResendMs;
                }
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
                        now - p.progress >= p.resend) {
                        p.cursor = p.next;
                        p.progress = now;
                        p.probe = -1; // its answer would be ambiguous after a resend
                        p.resend = (std::min)(p.resend * 2, kResendMs);
                    }

                    constexpr size_t kPayloadRoom = kMaxPacket - sizeof(Header);
                    int limit = (std::min)(stream_end, p.next + kWindow);
                    for (int n = 0; n < kPacketsPerCall && p.cursor < limit; ++n) {
                        // Restart timer when leaving idle so the first tick is not resent immediately.
                        bool was_idle = (p.cursor == p.next);
                        uint8_t buf[kMaxPacket];

                        // (a) Take new ticks forward from cursor; at least one always fits.
                        int first = p.cursor;
                        int count = 0;
                        size_t payload = 0;
                        while (first + count < limit && count < kTicksPerPacket) {
                            const Tick& cur = ticks_[static_cast<size_t>(first + count - first_)];
                            const Tick* prev = (count > 0)
                                                   ? &ticks_[static_cast<size_t>(first + count - 1 - first_)]
                                                   : nullptr;
                            size_t len = EncodeTick(cur, prev, buf + sizeof(Header) + payload,
                                                    kPayloadRoom - payload);
                            if (len == 0)
                                break;
                            payload += len;
                            ++count;
                        }
                        int last = first + count;

                        // (b) Repeat unconfirmed ticks before cursor while the whole packet still fits.
                        while (count < kTicksPerPacket && first > p.next) {
                            int try_first = first - 1;
                            int try_count = last - try_first;
                            uint8_t trial[kPayloadRoom];
                            const Tick* ptrs[kTicksPerPacket];
                            for (int i = 0; i < try_count; ++i)
                                ptrs[i] = &ticks_[static_cast<size_t>(try_first + i - first_)];
                            size_t try_payload = EncodeTicks(ptrs, try_count, trial, kPayloadRoom);
                            if (try_payload == 0)
                                break;
                            std::memcpy(buf + sizeof(Header), trial, try_payload);
                            payload = try_payload;
                            first = try_first;
                            count = try_count;
                        }

                        Header h{};
                        h.magic = kMagic;
                        h.version = kVersion;
                        h.kind = kKindTicks;
                        h.ticks = static_cast<uint8_t>(count);
                        h.flags = flags;
                        h.nonce = p.nonce;
                        h.first = first;
                        std::memcpy(buf, &h, sizeof(h));

                        send(p.id, buf, static_cast<int>(sizeof(h) + payload));
                        if (was_idle)
                            p.progress = now;
                        if (last > p.high) {
                            if (p.probe < 0) {
                                p.probe = last - 1;
                                p.probe_at = now;
                            }
                            p.high = last;
                        }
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
            if (!data || size < sizeof(Header) || size > kMaxPacket)
                return false;

            Header h{};
            std::memcpy(&h, data, sizeof(h));
            if (h.magic != kMagic || h.version != kVersion || h.kind != kKindTicks ||
                h.nonce != nonce_ || h.ticks > kTicksPerPacket || h.first > INT32_MAX - kTicksPerPacket)
                return false;

            const auto* bytes = static_cast<const uint8_t*>(data);
            size_t pos = sizeof(Header);
            Tick decoded[kTicksPerPacket]{};
            const Tick* prev = nullptr;
            for (int i = 0; i < h.ticks; ++i) {
                size_t len = DecodeTick(bytes + pos, size - pos, prev, h.first + i, decoded[i]);
                if (len == 0)
                    return false;
                pos += len;
                prev = &decoded[i];
            }
            if (pos != size)
                return false;

            started_ = (h.flags & kTicksStarted) != 0;
            if (h.flags & kTicksLeaving)
                leaving_ = true;
            heard_ = now;

            for (int i = 0; i < h.ticks; ++i) {
                // Packets overtake each other all the time on a real link, so ticks ahead of the next one are kept, not dropped.
                if (decoded[i].index >= next_ && decoded[i].index - next_ < kWindow)
                    early_.emplace(decoded[i].index, decoded[i]);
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
