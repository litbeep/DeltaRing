#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

// Client-driven unreliable chunk transfer for sending the host's packed world state.
namespace MCC::Online::WorldLink {
    constexpr uint32_t kMagic = 0x57544944;
    constexpr uint32_t kSaveMagic = 0x53544944;
    constexpr uint8_t kVersion = 2;
    constexpr uint8_t kKindWant = 1;
    constexpr uint8_t kKindChunk = 2;
    constexpr uint8_t kKindRefuse = 3;
    constexpr uint8_t kWantDone = 1;

    constexpr int kMaxPacket = 1196;
    constexpr int kChunk = 1100;
    constexpr int kMaxChunks = 2048;
    constexpr size_t kMaxBytes = static_cast<size_t>(kMaxChunks) * static_cast<size_t>(kChunk);
    constexpr int kBitmapBytes = kMaxChunks / 8;
    constexpr int kMaxClients = 4;
    constexpr int kStopSends = 3;

    constexpr uint64_t kWantMs = 100;
    constexpr uint64_t kResendMs = 400;
    constexpr uint64_t kForgetMs = 3000;
    constexpr uint64_t kReuseMs = 1000;
    constexpr uint64_t kBytesPerSecond = 400 * 1024;
    constexpr uint64_t kBurst = 32 * 1024;

    // Each client's pieces have their own speed below that, or on a slow upload the ticks wait behind them.
    // It grows until the pieces take longer than the line's own delay explains, or many get lost, and then falls to
    // half of what arrived: on a slow line that empties the queue, on a good one a false alarm costs little.
    constexpr double kStartRate = 50.0 * 1024.0;
    constexpr double kMinRate = 24.0 * 1024.0;  // 700 KB in 30 s, the longest a client waits
    constexpr double kFastFactor = 1.25;        // per report, until it has to slow down
    constexpr double kGrowFactor = 1.05;        // per report after that
    constexpr double kSlowFactor = 0.5;         // of what arrived
    constexpr double kRateBurstSeconds = 0.05;
    constexpr double kQueueMs = 45.0;           // more than the 16 ms steps of both machines' clocks and frames
    constexpr double kMaxJitterMs = 40.0;       // of the measured jitter, what is allowed on top
    constexpr double kTripShare = 0.5;          // of a new report in the averages
    constexpr double kJitterShare = 0.125;
    constexpr uint64_t kSlowerMs = 200;         // time for a slower speed to show
    constexpr uint64_t kMaxResendMs = 2000;
    constexpr uint32_t kMinLossResends = 4;

    // Metadata carried in every chunk; `save` is opaque to the protocol.
    // 56 bytes
    struct Info {
        int32_t tick;
        uint32_t seed;
        uint32_t raw_size;
        uint32_t gone;
        uint64_t hash;
        int32_t searches;
        uint32_t attempt;           // 0 for a repair; the resume attempt number otherwise
        uint8_t has_checkpoint;
        uint8_t save[23];
    };

    // client -> host, 288 bytes
    struct Want {
        uint32_t magic;
        uint8_t version;
        uint8_t kind;
        uint8_t client;
        uint8_t flags;
        uint32_t nonce;
        uint32_t request;
        int32_t played;
        uint8_t hash[8];            // Info::hash of the snapshot that `have` belongs to, 0 before the first chunk
        uint8_t have[kBitmapBytes];
        uint32_t ready;             // attempt number once the receiver has everything in place, else 0
    };

    // host -> client, 88 bytes + data (up to kChunk)
    struct Chunk {
        uint32_t magic;
        uint8_t version;
        uint8_t kind;
        uint8_t pad[2];
        uint32_t nonce;
        uint32_t request;
        Info info;
        uint32_t total;
        uint16_t index;
        uint16_t count;
        uint16_t size;
        uint8_t pad2[6];
    };

    // host -> client, 16 bytes
    struct Refuse {
        uint32_t magic;
        uint8_t version;
        uint8_t kind;
        uint8_t reason;
        uint8_t pad;
        uint32_t nonce;
        uint32_t request;
    };

    static_assert(sizeof(Info) == 56, "Info must be 56 bytes");
    static_assert(sizeof(Want) == 32 + kBitmapBytes, "Want must be 288 bytes");
    static_assert(sizeof(Want) <= kMaxPacket, "Want must fit kMaxPacket");
    static_assert(sizeof(Chunk) == 88, "Chunk header must be 88 bytes");
    static_assert(sizeof(Chunk) + kChunk <= kMaxPacket, "Full chunk packet must fit kMaxPacket");
    static_assert(sizeof(Refuse) == 16, "Refuse must be 16 bytes");
    static_assert(sizeof(Refuse) <= kMaxPacket, "Refuse must fit kMaxPacket");

    inline bool IsPacket(const void* data, size_t size, uint32_t magic = kMagic) {
        if (!data || size < sizeof(uint32_t))
            return false;
        uint32_t packet_magic = 0;
        std::memcpy(&packet_magic, data, sizeof(packet_magic));
        return packet_magic == magic;
    }

    struct Snapshot {
        Info info{};
        std::vector<uint8_t> data;
        uint64_t made = 0;
    };

    inline bool HasBit(const uint8_t* bits, int index) {
        return (bits[index >> 3] & (1u << (index & 7))) != 0;
    }

    inline void SetBit(uint8_t* bits, int index) {
        bits[index >> 3] = static_cast<uint8_t>(bits[index >> 3] | (1u << (index & 7)));
    }

    inline int ChunkCount(size_t total) {
        if (total == 0 || total > kMaxBytes)
            return 0;
        return static_cast<int>((total + static_cast<size_t>(kChunk) - 1) / static_cast<size_t>(kChunk));
    }

    inline size_t ChunkSize(size_t total, int index) {
        size_t offset = static_cast<size_t>(index) * static_cast<size_t>(kChunk);
        if (offset >= total)
            return 0;
        return (std::min)(static_cast<size_t>(kChunk), total - offset);
    }

    inline bool SameInfo(const Info& a, const Info& b) {
        return std::memcmp(&a, &b, sizeof(Info)) == 0;
    }

    class Host {
    public:
        // yields: gives way to the ticks on a slow upload. Not when everybody waits for the transfer anyway.
        explicit Host(uint32_t magic = kMagic, bool yields = true) : magic_(magic), yields_(yields) {}

        void Reset() {
            for (Slot& s : slots_)
                s = Slot{};
            tokens_ = static_cast<double>(kBurst);
            last_clock_ = 0;
            has_clock_ = false;
            rr_ = 1;
        }

        bool OnPacket(uint64_t from, int client_expected, uint32_t nonce_expected,
                      const void* data, size_t size, uint64_t now) {
            if (!data || size != sizeof(Want))
                return false;
            if (client_expected < 1 || client_expected >= kMaxClients)
                return false;

            Want w{};
            std::memcpy(&w, data, sizeof(w));
            if (w.magic != magic_ || w.version != kVersion || w.kind != kKindWant)
                return false;
            if (w.client != static_cast<uint8_t>(client_expected))
                return false;
            if (nonce_expected == 0 ? w.nonce == 0 : w.nonce != nonce_expected)
                return false;

            Slot& s = slots_[w.client];
            if (s.active && IsExpired(s, now))
                s = Slot{};

            if (w.flags & kWantDone) {
                if (s.active && s.from == from && s.nonce == w.nonce && s.request == w.request)
                    s = Slot{};
                return true;
            }

            if (s.active && s.from == from && s.nonce == w.nonce) {
                if (w.request == s.request) {
                    s.heard = now;
                    // After a break in the line the host may have made another snapshot for the same request.
                    // OR so a reordered older Want of the same request never clears a received bit.
                    if (s.snapshot && std::memcmp(w.hash, &s.snapshot->info.hash, sizeof(w.hash)) == 0) {
                        bool has_sample = false;
                        uint64_t trip = 0;
                        for (int idx = 0; idx < s.count; ++idx) {
                            if (HasBit(s.have, idx) || !HasBit(w.have, idx))
                                continue;
                            s.arrived_since += sizeof(Chunk) + ChunkSize(s.snapshot->data.size(), idx);
                            if (s.times[idx] == 1) {
                                uint64_t sample = now >= s.sent_at[idx] ? now - s.sent_at[idx] : 0;
                                if (!has_sample || sample < trip) {
                                    has_sample = true;
                                    trip = sample;
                                }
                            }
                        }
                        for (int i = 0; i < kBitmapBytes; ++i)
                            s.have[i] = static_cast<uint8_t>(s.have[i] | w.have[i]);
                        if (w.ready != 0 && w.ready == s.snapshot->info.attempt)
                            s.ready = w.ready;
                        UpdateRate(s, now, has_sample, trip);
                    }
                    return true;
                }
                if (static_cast<int32_t>(w.request - s.request) < 0)
                    return false;
            }

            s = Slot{};
            s.active = true;
            s.from = from;
            s.nonce = w.nonce;
            s.request = w.request;
            s.played = w.played;
            s.heard = now;

            std::shared_ptr<const Snapshot> reusable;
            for (int i = 1; i < kMaxClients; ++i) {
                if (i == static_cast<int>(w.client))
                    continue;
                const Slot& other = slots_[i];
                if (!other.active || IsExpired(other, now) || !other.snapshot)
                    continue;
                if (other.snapshot->data.empty() || other.snapshot->data.size() > kMaxBytes)
                    continue;
                if (now >= other.snapshot->made && now - other.snapshot->made < kReuseMs &&
                    other.snapshot->info.tick >= s.played) {
                    if (!reusable || other.snapshot->made >= reusable->made)
                        reusable = other.snapshot;
                }
            }
            if (reusable) {
                s.snapshot = std::move(reusable);
                s.count = ChunkCount(s.snapshot->data.size());
                s.next_index = 0;
                ResetRate(s, now);
            }
            return true;
        }

        // Clients in the middle of a transfer, a bit per client: from the first request until they have loaded the world.
        uint32_t Clients(uint64_t now) const {
            uint32_t mask = 0;
            for (int i = 1; i < kMaxClients; ++i) {
                const Slot& s = slots_[i];
                if (s.active && !IsExpired(s, now) && !s.refused)
                    mask |= 1u << i;
            }
            return mask;
        }

        bool Wanted(uint64_t now) const {
            for (int i = 1; i < kMaxClients; ++i) {
                const Slot& s = slots_[i];
                if (s.active && !IsExpired(s, now) && !s.snapshot && !s.refused)
                    return true;
            }
            return false;
        }

        int WantedTick(uint64_t now) const {
            bool found = false;
            int highest = 0;
            for (int i = 1; i < kMaxClients; ++i) {
                const Slot& s = slots_[i];
                if (s.active && !IsExpired(s, now) && !s.snapshot && !s.refused) {
                    if (!found || s.played > highest) {
                        highest = s.played;
                        found = true;
                    }
                }
            }
            return highest;
        }

        void Provide(std::shared_ptr<const Snapshot> snap, uint64_t now) {
            bool valid = snap && !snap->data.empty() && snap->data.size() <= kMaxBytes;
            int count = valid ? ChunkCount(snap->data.size()) : 0;
            for (int i = 1; i < kMaxClients; ++i) {
                Slot& s = slots_[i];
                if (!s.active)
                    continue;
                if (IsExpired(s, now)) {
                    s = Slot{};
                    continue;
                }
                if (s.snapshot || s.refused)
                    continue;
                if (!valid) {
                    s.refused = true;
                    s.refuse_reason = 1;
                    s.has_refuse_sent = false;
                } else if (s.played <= snap->info.tick) {
                    s.snapshot = snap;
                    s.count = count;
                    s.next_index = 0;
                    ResetRate(s, now);
                }
            }
        }

        void Refuse(uint8_t reason, uint64_t now) {
            for (int i = 1; i < kMaxClients; ++i) {
                Slot& s = slots_[i];
                if (!s.active)
                    continue;
                if (IsExpired(s, now)) {
                    s = Slot{};
                    continue;
                }
                if (!s.snapshot && !s.refused) {
                    s.refused = true;
                    s.refuse_reason = reason;
                    s.has_refuse_sent = false;
                }
            }
        }

        template<class Send>
        void Service(uint64_t now, Send&& send) {
            for (int i = 1; i < kMaxClients; ++i) {
                if (slots_[i].active && IsExpired(slots_[i], now))
                    slots_[i] = Slot{};
            }

            if (!has_clock_) {
                has_clock_ = true;
                last_clock_ = now;
                tokens_ = static_cast<double>(kBurst);
            } else if (now > last_clock_) {
                double dt_ms = static_cast<double>(now - last_clock_);
                double refill = dt_ms * (static_cast<double>(kBytesPerSecond) / 1000.0);
                tokens_ = (std::min)(static_cast<double>(kBurst), tokens_ + refill);
                for (int i = 1; i < kMaxClients; ++i) {
                    Slot& s = slots_[i];
                    if (!s.active || !s.snapshot)
                        continue;
                    double slot_refill = dt_ms * (s.rate / 1000.0);
                    s.budget = (std::min)(SlotBurst(s.rate), s.budget + slot_refill);
                }
                last_clock_ = now;
            }

            for (int i = 1; i < kMaxClients; ++i) {
                Slot& s = slots_[i];
                if (!s.active || !s.refused)
                    continue;
                bool due = !s.has_refuse_sent || (now >= s.refuse_sent && now - s.refuse_sent >= kWantMs);
                if (!due)
                    continue;
                if (tokens_ < static_cast<double>(sizeof(WorldLink::Refuse)))
                    continue;
                WorldLink::Refuse r{};
                r.magic = magic_;
                r.version = kVersion;
                r.kind = kKindRefuse;
                r.reason = s.refuse_reason;
                r.nonce = s.nonce;
                r.request = s.request;
                send(s.from, &r, static_cast<int>(sizeof(r)));
                tokens_ -= static_cast<double>(sizeof(r));
                s.refuse_sent = now;
                s.has_refuse_sent = true;
            }

            for (;;) {
                bool sent_any = false;
                for (int step = 0; step < kMaxClients; ++step) {
                    int c = (rr_ + step) % kMaxClients;
                    if (c == 0)
                        continue;
                    Slot& s = slots_[c];
                    if (!s.active || !s.snapshot || s.count <= 0)
                        continue;

                    uint64_t resend_ms = ResendDelay(s);
                    int found = -1;
                    for (int n = 0; n < s.count; ++n) {
                        int idx = (s.next_index + n) % s.count;
                        if (HasBit(s.have, idx))
                            continue;
                        if (s.times[idx] == 0 || (now >= s.sent_at[idx] && now - s.sent_at[idx] >= resend_ms)) {
                            found = idx;
                            break;
                        }
                    }
                    if (found < 0)
                        continue;

                    size_t payload_size = ChunkSize(s.snapshot->data.size(), found);
                    size_t pkt_size = sizeof(Chunk) + payload_size;
                    if (tokens_ < static_cast<double>(pkt_size) || (yields_ && s.budget < static_cast<double>(pkt_size)))
                        continue;

                    uint8_t buf[kMaxPacket];
                    Chunk hdr{};
                    hdr.magic = magic_;
                    hdr.version = kVersion;
                    hdr.kind = kKindChunk;
                    hdr.nonce = s.nonce;
                    hdr.request = s.request;
                    hdr.info = s.snapshot->info;
                    hdr.total = static_cast<uint32_t>(s.snapshot->data.size());
                    hdr.index = static_cast<uint16_t>(found);
                    hdr.count = static_cast<uint16_t>(s.count);
                    hdr.size = static_cast<uint16_t>(payload_size);
                    std::memcpy(buf, &hdr, sizeof(hdr));
                    std::memcpy(buf + sizeof(hdr),
                                s.snapshot->data.data() + static_cast<size_t>(found) * static_cast<size_t>(kChunk),
                                payload_size);

                    send(s.from, buf, static_cast<int>(pkt_size));
                    tokens_ -= static_cast<double>(pkt_size);
                    s.budget -= static_cast<double>(pkt_size);
                    if (s.times[found] > 0)
                        ++s.resent_since;
                    ++s.sent_since;
                    s.bytes_since += pkt_size;
                    if (s.times[found] < 255)
                        ++s.times[found];
                    s.sent_at[found] = now;
                    s.next_index = (found + 1) % s.count;
                    rr_ = (c + 1) % kMaxClients;
                    sent_any = true;
                    break;
                }
                if (!sent_any)
                    break;
            }
        }

        bool Busy() const {
            for (int i = 1; i < kMaxClients; ++i) {
                if (slots_[i].active)
                    return true;
            }
            return false;
        }

        bool Ready(int client, uint32_t attempt, uint64_t now) const {
            if (client < 1 || client >= kMaxClients || attempt == 0)
                return false;
            const Slot& s = slots_[client];
            return s.active && !IsExpired(s, now) && s.ready == attempt;
        }

    private:
        struct Slot {
            bool active = false;
            uint64_t from = 0;
            uint32_t nonce = 0;
            uint32_t request = 0;
            int32_t played = 0;
            uint64_t heard = 0;
            uint8_t have[kBitmapBytes]{};
            std::shared_ptr<const Snapshot> snapshot;
            int count = 0;
            int next_index = 0;
            uint8_t times[kMaxChunks]{};
            uint64_t sent_at[kMaxChunks]{};
            double rate = kStartRate;
            double budget = SlotBurst(kStartRate);
            bool fast_start = true;
            bool has_trip = false;
            double trip_smooth = 0.0;   // how long a piece takes until its report is back
            double trip_best = 0.0;     // the smallest trip_smooth
            double jitter = 0.0;        // how far one report is off, on average
            bool has_slower = false;
            uint64_t slower_at = 0;
            bool has_report = false;
            uint64_t report_at = 0;
            double arrived_rate = 0.0;  // bytes/s, smoothed
            size_t arrived_since = 0;
            uint32_t sent_since = 0;
            uint32_t resent_since = 0;
            size_t bytes_since = 0;
            bool refused = false;
            uint8_t refuse_reason = 0;
            bool has_refuse_sent = false;
            uint64_t refuse_sent = 0;
            uint32_t ready = 0;
        };

        static double SlotBurst(double rate) {
            return (std::max)(static_cast<double>(2 * kMaxPacket), rate * kRateBurstSeconds);
        }

        static void ResetRate(Slot& s, uint64_t now) {
            s.rate = kStartRate;
            s.budget = SlotBurst(kStartRate);
            s.fast_start = true;
            s.has_trip = false;
            s.trip_smooth = 0.0;
            s.trip_best = 0.0;
            s.jitter = 0.0;
            s.has_slower = false;
            s.slower_at = 0;
            s.has_report = true;
            s.report_at = now;
            s.arrived_rate = 0.0;
            s.arrived_since = 0;
            s.sent_since = 0;
            s.resent_since = 0;
            s.bytes_since = 0;
        }

        static uint64_t ResendDelay(const Slot& s) {
            if (!s.has_trip)
                return kResendMs;
            uint64_t calc = static_cast<uint64_t>(2.0 * s.trip_smooth + static_cast<double>(2 * kWantMs));
            return (std::clamp)(calc, kResendMs, kMaxResendMs);
        }

        static void UpdateRate(Slot& s, uint64_t now, bool has_sample, uint64_t trip) {
            if (has_sample) {
                double sample = static_cast<double>(trip);
                if (!s.has_trip) {
                    s.has_trip = true;
                    s.trip_smooth = sample;
                    s.trip_best = sample;
                } else {
                    double off = sample > s.trip_smooth ? sample - s.trip_smooth : s.trip_smooth - sample;
                    s.jitter += (off - s.jitter) * kJitterShare;
                    s.trip_smooth += (sample - s.trip_smooth) * kTripShare;
                    s.trip_best = (std::min)(s.trip_best, s.trip_smooth);
                }
            }

            bool lossy = s.resent_since >= kMinLossResends && s.resent_since * 5 > s.sent_since;
            if (!has_sample && !lossy)
                return;

            double dt_s = (s.has_report && now > s.report_at) ? static_cast<double>(now - s.report_at) / 1000.0 : 0.0;
            if (dt_s > 0.0) {
                double arrived = static_cast<double>(s.arrived_since) / dt_s;
                s.arrived_rate = s.arrived_rate > 0.0 ? s.arrived_rate * 0.5 + arrived * 0.5 : arrived;
            }

            bool queue = has_sample && s.trip_smooth > s.trip_best + kQueueMs + (std::min)(s.jitter, kMaxJitterMs);
            if (lossy || queue) {
                s.fast_start = false;
                if (!s.has_slower || (now >= s.slower_at && now - s.slower_at >= kSlowerMs)) {
                    s.rate = (std::max)(kMinRate, (std::min)(s.rate, s.arrived_rate) * kSlowFactor);
                    s.budget = (std::min)(s.budget, SlotBurst(s.rate));
                    s.slower_at = now;
                    s.has_slower = true;
                }
            } else {
                double allowed = dt_s * s.rate;
                if (allowed <= 0.0 || static_cast<double>(s.bytes_since) >= 0.5 * allowed) {
                    double next = s.rate * (s.fast_start ? kFastFactor : kGrowFactor);
                    s.rate = (std::min)(static_cast<double>(kBytesPerSecond), next);
                }
            }

            s.arrived_since = 0;
            s.sent_since = 0;
            s.resent_since = 0;
            s.bytes_since = 0;
            s.report_at = now;
            s.has_report = true;
        }

        static bool IsExpired(const Slot& s, uint64_t now) {
            return now >= s.heard && now - s.heard >= kForgetMs;
        }

        uint32_t magic_;
        bool yields_;
        Slot slots_[kMaxClients]{};
        double tokens_ = static_cast<double>(kBurst);
        uint64_t last_clock_ = 0;
        bool has_clock_ = false;
        int rr_ = 1;
    };

    class Client {
    public:
        explicit Client(uint32_t magic = kMagic) : magic_(magic) {}

        void Reset() {
            active_ = false;
            stopping_ = false;
            stop_left_ = 0;
            complete_ = false;
            refused_ = false;
            ready_ = 0;
            client_ = 0;
            nonce_ = 0;
            request_ = 0;
            played_ = 0;
            std::memset(have_, 0, sizeof(have_));
            info_ = Info{};
            has_info_ = false;
            total_ = 0;
            expected_ = 0;
            received_ = 0;
            data_.clear();
            has_sent_ = false;
            sent_ = 0;
            progress_ = 0;
        }

        void SetReady(uint32_t attempt) {
            ready_ = attempt;
        }

        void Start(uint8_t client, uint32_t nonce, uint32_t request, int32_t played, uint64_t now) {
            Reset();
            active_ = true;
            client_ = client;
            nonce_ = nonce;
            request_ = request;
            played_ = played;
            progress_ = now;
        }

        void Stop(uint64_t now) {
            (void)now;
            if (!active_ && !stopping_)
                return;
            active_ = false;
            stopping_ = true;
            stop_left_ = kStopSends;
            has_sent_ = false;
            sent_ = 0;
        }

        void OnPacket(const void* data, size_t size, uint64_t now) {
            (void)now;
            if (!active_ || refused_ || !data)
                return;

            if (size == sizeof(Refuse)) {
                Refuse r{};
                std::memcpy(&r, data, sizeof(r));
                if (r.magic == magic_ && r.version == kVersion && r.kind == kKindRefuse &&
                    r.nonce == nonce_ && r.request == request_) {
                    refused_ = true;
                }
                return;
            }

            if (complete_ || size < sizeof(Chunk))
                return;

            Chunk hdr{};
            std::memcpy(&hdr, data, sizeof(hdr));
            if (hdr.magic != magic_ || hdr.version != kVersion || hdr.kind != kKindChunk)
                return;
            if (hdr.nonce != nonce_ || hdr.request != request_)
                return;
            if (hdr.total == 0 || hdr.total > kMaxBytes)
                return;
            if (hdr.count == 0 || hdr.count > kMaxChunks)
                return;
            if (hdr.count != ChunkCount(hdr.total))
                return;
            if (hdr.index >= hdr.count)
                return;

            size_t expect_size = ChunkSize(hdr.total, hdr.index);
            if (hdr.size != expect_size || size != sizeof(Chunk) + expect_size)
                return;

            if (has_info_) {
                if (hdr.total != total_ || hdr.count != expected_ || !SameInfo(hdr.info, info_)) {
                    // Only a newer snapshot replaces the one being collected; the rest are late packets.
                    if (hdr.info.tick <= info_.tick)
                        return;
                    std::memset(have_, 0, sizeof(have_));
                    received_ = 0;
                    has_info_ = false;
                }
            }
            if (!has_info_) {
                info_ = hdr.info;
                total_ = hdr.total;
                expected_ = hdr.count;
                has_info_ = true;
                data_.assign(total_, 0);
            }

            if (HasBit(have_, hdr.index))
                return;

            const auto* payload = static_cast<const uint8_t*>(data) + sizeof(Chunk);
            std::memcpy(data_.data() + static_cast<size_t>(hdr.index) * static_cast<size_t>(kChunk),
                        payload, expect_size);
            SetBit(have_, hdr.index);
            ++received_;
            progress_ = now;
            if (received_ == expected_)
                complete_ = true;
        }

        template<class Send>
        void Service(uint64_t now, Send&& send) {
            if (active_ && !refused_ && (!complete_ || ready_ != 0)) {
                if (!has_sent_ || (now >= sent_ && now - sent_ >= kWantMs)) {
                    SendWant(0, send);
                    sent_ = now;
                    has_sent_ = true;
                }
            } else if (stopping_ && stop_left_ > 0) {
                if (!has_sent_ || (now >= sent_ && now - sent_ >= kWantMs)) {
                    SendWant(kWantDone, send);
                    --stop_left_;
                    if (stop_left_ == 0)
                        stopping_ = false;
                    sent_ = now;
                    has_sent_ = true;
                }
            }
        }

        bool active() const { return active_; }
        bool complete() const { return complete_; }
        bool refused() const { return refused_; }
        const Info& info() const { return info_; }
        const std::vector<uint8_t>& data() const { return data_; }
        int received() const { return received_; }
        int expected() const { return expected_; }
        uint64_t progress() const { return progress_; }

    private:
        template<class Send>
        void SendWant(uint8_t flags, Send&& send) {
            Want w{};
            w.magic = magic_;
            w.version = kVersion;
            w.kind = kKindWant;
            w.client = client_;
            w.flags = flags;
            w.nonce = nonce_;
            w.request = request_;
            w.played = played_;
            if (has_info_)
                std::memcpy(w.hash, &info_.hash, sizeof(w.hash));
            std::memcpy(w.have, have_, kBitmapBytes);
            w.ready = ready_;
            send(&w, static_cast<int>(sizeof(w)));
        }

        uint32_t magic_;
        bool active_ = false;
        bool stopping_ = false;
        int stop_left_ = 0;
        bool complete_ = false;
        bool refused_ = false;
        uint32_t ready_ = 0;
        uint8_t client_ = 0;
        uint32_t nonce_ = 0;
        uint32_t request_ = 0;
        int32_t played_ = 0;
        uint8_t have_[kBitmapBytes]{};
        Info info_{};
        bool has_info_ = false;
        uint32_t total_ = 0;
        int expected_ = 0;
        int received_ = 0;
        std::vector<uint8_t> data_;
        bool has_sent_ = false;
        uint64_t sent_ = 0;
        uint64_t progress_ = 0;
    };
}
