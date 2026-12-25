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
    constexpr uint8_t kVersion = 1;
    constexpr uint8_t kKindAck = 1;
    constexpr uint8_t kKindTicks = 2;
    constexpr int kMaxPacket = 1196;
    constexpr int kTicksPerPacket = 10;
    constexpr int kWindow = 120;
    constexpr int kPacketsPerCall = 4;
    constexpr int kMaxClients = 4;
    constexpr uint64_t kResendMs = 500;
    constexpr uint64_t kIdleMs = 500;
    constexpr uint64_t kAckMs = 100;
    constexpr uint64_t kPeerTimeoutMs = 10000;

    // 108 bytes = the engine's record; "time" carries the simulation seed.
    struct Tick {
        uint8_t actions[96];
        int32_t state;
        int32_t index;
        uint32_t seed;
    };

    // client -> host, 16 bytes
    struct Ack {
        uint32_t magic;
        uint8_t version;
        uint8_t kind;
        uint8_t client;
        uint8_t count;
        uint32_t nonce;
        int32_t next;
    };

    // host -> client, 16 bytes + ticks
    struct Header {
        uint32_t magic;
        uint8_t version;
        uint8_t kind;
        uint8_t ticks;
        uint8_t started;
        uint32_t nonce;
        int32_t first;
    };

    static_assert(sizeof(Tick) == 108, "Tick must match 108-byte engine record");
    static_assert(sizeof(Ack) == 16, "Ack must be 16 bytes");
    static_assert(sizeof(Header) == 16, "Header must be 16 bytes");
    static_assert(sizeof(Header) + kTicksPerPacket * sizeof(Tick) <= kMaxPacket,
                  "Full tick packet must fit kMaxPacket");

    class Host {
    public:
        struct Peer {
            uint64_t id = 0;
            uint32_t nonce = 0;
            int next = 0;
            int cursor = 0;
            uint64_t heard = 0;
            uint64_t progress = 0;
            uint64_t sent = 0;
            bool connected = false;
            bool has_sent = false;
        };

        void Reset() {
            ticks_.clear();
            first_ = 0;
            for (Peer& p : peers_)
                p = Peer{};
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

        bool OnAck(uint64_t from, const void* data, size_t size, int count, uint64_t now) {
            if (!data || size != sizeof(Ack))
                return false;

            Ack ack{};
            std::memcpy(&ack, data, sizeof(ack));
            if (ack.magic != kMagic || ack.version != kVersion || ack.kind != kKindAck)
                return false;
            if (ack.client < 2 || ack.client >= kMaxClients || ack.client >= count ||
                ack.count != count)
                return false;

            Peer& p = peers_[ack.client];
            // A new game on the client, or another machine. A late ack of its previous game lands here too; its next ack repairs that.
            if (!p.connected || ack.nonce != p.nonce || from != p.id) {
                p.id = from;
                p.nonce = ack.nonce;
                p.next = ack.next;
                p.cursor = ack.next;
                p.heard = now;
                p.progress = now;
                p.has_sent = false;
                p.connected = true;
                return true;
            }

            p.heard = now;
            if (ack.next > p.next && ack.next <= end()) {
                p.next = ack.next;
                p.progress = now;
            }
            return true;
        }

        template<class Send>
        void Service(uint64_t now, bool started, Send&& send) {
            int stream_end = end();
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
                        h.started = started ? 1 : 0;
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

                if (!sent_now && (!p.has_sent || (now >= p.sent && now - p.sent >= kIdleMs))) {
                    Header h{};
                    h.magic = kMagic;
                    h.version = kVersion;
                    h.kind = kKindTicks;
                    h.ticks = 0;
                    h.started = started ? 1 : 0;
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
        std::deque<Tick> ticks_;
        int first_ = 0;
        Peer peers_[kMaxClients]{};
    };

    class Client {
    public:
        void Reset(uint32_t nonce, int next) {
            queue_.clear();
            early_.clear();
            nonce_ = nonce;
            next_ = next;
            started_ = false;
            heard_ = 0;
            sent_ = 0;
            has_sent_ = false;
            dirty_ = false;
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

            started_ = h.started != 0;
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
        void Service(uint64_t now, int client, int count, Send&& send) {
            if (!dirty_ && has_sent_ && now >= sent_ && now - sent_ < kAckMs)
                return;

            Ack ack{};
            ack.magic = kMagic;
            ack.version = kVersion;
            ack.kind = kKindAck;
            ack.client = static_cast<uint8_t>(client);
            ack.count = static_cast<uint8_t>(count);
            ack.nonce = nonce_;
            ack.next = next_;
            send(&ack, static_cast<int>(sizeof(ack)));

            dirty_ = false;
            sent_ = now;
            has_sent_ = true;
        }

        bool started() const { return started_; }
        int next() const { return next_; }
        size_t waiting() const { return queue_.size(); }
        uint64_t heard() const { return heard_; }

    private:
        std::deque<Tick> queue_;
        std::map<int, Tick> early_;
        uint32_t nonce_ = 0;
        int next_ = 0;
        bool started_ = false;
        uint64_t heard_ = 0;
        uint64_t sent_ = 0;
        bool has_sent_ = false;
        bool dirty_ = false;
    };
}
