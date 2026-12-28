#include "../src/mcc/online/WorldLink.h"
#include "../src/mcc/online/Pack.cpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

#define CHECK(expr)                                                                 \
    do {                                                                            \
        if (!(expr)) {                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);    \
            std::exit(1);                                                           \
        }                                                                           \
    } while (0)

namespace WL = MCC::Online::WorldLink;
namespace Pack = MCC::Online::Pack;

static WL::Info MakeInfo(int32_t tick, uint32_t raw_size, uint64_t hash) {
    WL::Info info{};
    info.tick = tick;
    info.seed = 0x12345678u ^ static_cast<uint32_t>(tick);
    info.raw_size = raw_size;
    info.gone = 0x4u;
    info.hash = hash;
    info.has_checkpoint = 1;
    for (size_t i = 0; i < sizeof(info.save); ++i)
        info.save[i] = static_cast<uint8_t>(0xA0 + i);
    return info;
}

static std::vector<uint8_t> MakeBlob(size_t size, uint32_t seed) {
    std::vector<uint8_t> out(size);
    uint32_t x = seed;
    for (size_t i = 0; i < size; ++i) {
        x = x * 1664525u + 1013904223u;
        out[i] = static_cast<uint8_t>((x >> 24) & 0xFF);
    }
    return out;
}

static std::shared_ptr<const WL::Snapshot> MakeSnapshot(int32_t tick, size_t size, uint64_t made,
                                                        uint32_t seed = 1u) {
    auto snap = std::make_shared<WL::Snapshot>();
    snap->data = MakeBlob(size, seed);
    snap->info = MakeInfo(tick, static_cast<uint32_t>(size * 10),
                          Pack::Hash(snap->data.data(), snap->data.size()));
    snap->made = made;
    return snap;
}

static std::vector<uint8_t> MakeWantPacket(uint8_t client, uint32_t nonce, uint32_t request,
                                           int32_t played, uint8_t flags = 0) {
    WL::Want w{};
    w.magic = WL::kMagic;
    w.version = WL::kVersion;
    w.kind = WL::kKindWant;
    w.client = client;
    w.flags = flags;
    w.nonce = nonce;
    w.request = request;
    w.played = played;
    std::vector<uint8_t> buf(sizeof(w));
    std::memcpy(buf.data(), &w, sizeof(w));
    return buf;
}

static std::vector<uint8_t> MakeChunkPacket(uint32_t nonce, uint32_t request, const WL::Info& info,
                                            uint32_t total, uint16_t index, uint16_t count,
                                            const uint8_t* payload, uint16_t payload_size) {
    WL::Chunk c{};
    c.magic = WL::kMagic;
    c.version = WL::kVersion;
    c.kind = WL::kKindChunk;
    c.nonce = nonce;
    c.request = request;
    c.info = info;
    c.total = total;
    c.index = index;
    c.count = count;
    c.size = payload_size;
    std::vector<uint8_t> buf(sizeof(c) + payload_size);
    std::memcpy(buf.data(), &c, sizeof(c));
    if (payload && payload_size > 0)
        std::memcpy(buf.data() + sizeof(c), payload, payload_size);
    return buf;
}

struct WirePacket {
    uint64_t deliver_at = 0;
    uint64_t from = 0;
    uint64_t to = 0;
    std::vector<uint8_t> bytes;
};

struct FakeNetwork {
    std::mt19937 rng;
    double drop_prob = 0.0;
    double dup_prob = 0.0;
    uint64_t min_delay = 0;
    uint64_t max_delay = 0;
    std::vector<WirePacket> queue;

    explicit FakeNetwork(uint32_t seed) : rng(seed) {}

    void Send(uint64_t now, uint64_t from, uint64_t to, const void* data, int size) {
        std::uniform_real_distribution<double> uni(0.0, 1.0);
        std::uniform_int_distribution<uint64_t> delay(min_delay, max_delay);
        if (uni(rng) < drop_prob)
            return;

        int copies = (uni(rng) < dup_prob) ? 2 : 1;
        for (int i = 0; i < copies; ++i) {
            WirePacket pkt;
            pkt.deliver_at = now + delay(rng);
            pkt.from = from;
            pkt.to = to;
            const auto* raw = static_cast<const uint8_t*>(data);
            pkt.bytes.assign(raw, raw + size);
            queue.push_back(std::move(pkt));
        }
    }

    template<class DeliverFn>
    void Deliver(uint64_t now, DeliverFn&& fn) {
        size_t write = 0;
        for (size_t i = 0; i < queue.size(); ++i) {
            if (queue[i].deliver_at <= now) {
                WirePacket pkt = std::move(queue[i]);
                fn(pkt.from, pkt.to, pkt.bytes.data(), pkt.bytes.size());
            } else {
                if (write != i)
                    queue[write] = std::move(queue[i]);
                ++write;
            }
        }
        queue.resize(write);
    }
};

static void TestCleanTransfer() {
    constexpr uint64_t kHostId = 1;
    constexpr uint64_t kClientId = 2;
    constexpr uint32_t kNonce = 0xCAFEBABEu;
    constexpr size_t kSize = 430000;

    auto snap = MakeSnapshot(500, kSize, 0, 777u);
    WL::Host host;
    WL::Client client;
    client.Start(1, kNonce, 1, 450, 0);

    uint64_t finished_at = 0;
    for (uint64_t now = 0; now < 5000; now += 16) {
        client.Service(now, [&](const void* data, int size) {
            CHECK(WL::IsPacket(data, static_cast<size_t>(size)));
            CHECK(host.OnPacket(kClientId, 1, kNonce, data, static_cast<size_t>(size), now));
        });
        if (host.Wanted(now)) {
            CHECK(host.WantedTick(now) == 450);
            host.Provide(snap, now);
        }
        host.Service(now, [&](uint64_t to, const void* data, int size) {
            CHECK(to == kClientId);
            CHECK(WL::IsPacket(data, static_cast<size_t>(size)));
            client.OnPacket(data, static_cast<size_t>(size), now);
        });
        if (client.complete()) {
            finished_at = now;
            break;
        }
    }

    CHECK(client.complete());
    CHECK(!client.refused());
    CHECK(finished_at < 2500); // 1.6 s at full speed, plus the slow start
    CHECK(client.received() == client.expected());
    CHECK(client.progress() == finished_at);
    CHECK(client.data() == snap->data);
    CHECK(std::memcmp(&client.info(), &snap->info, sizeof(WL::Info)) == 0);
    (void)kHostId;
}

static void TestLossyTransfer() {
    constexpr uint64_t kHostId = 1;
    constexpr uint64_t kClientId = 20;
    constexpr uint32_t kNonce = 0x11223344u;
    constexpr size_t kSize = 430000;

    for (uint32_t seed = 1; seed <= 20; ++seed) {
        auto snap = MakeSnapshot(200, kSize, 0, seed * 31u);
        WL::Host host;
        WL::Client client;
        client.Start(2, kNonce, seed, 100, 0);

        FakeNetwork net(seed * 997u);
        net.drop_prob = 0.10;
        net.dup_prob = 0.10;
        net.min_delay = 40;
        net.max_delay = 300;

        bool provided = false;
        for (uint64_t now = 0; now < 30000; now += 16) {
            net.Deliver(now, [&](uint64_t from, uint64_t to, const void* data, size_t size) {
                if (to == kHostId)
                    host.OnPacket(from, 2, kNonce, data, size, now);
                else if (to == kClientId)
                    client.OnPacket(data, size, now);
            });
            if (!provided && host.Wanted(now)) {
                host.Provide(snap, now);
                provided = true;
            }
            client.Service(now, [&](const void* data, int size) {
                net.Send(now, kClientId, kHostId, data, size);
            });
            host.Service(now, [&](uint64_t to, const void* data, int size) {
                net.Send(now, kHostId, to, data, size);
            });
            if (client.complete())
                break;
        }
        CHECK(provided);
        CHECK(client.complete());
        CHECK(client.data() == snap->data);
    }
}

static void TestTwoClientsShareBandwidth() {
    constexpr uint64_t kHostId = 1;
    constexpr uint64_t kC1 = 101;
    constexpr uint64_t kC2 = 102;
    constexpr uint32_t kN1 = 0xAAA1u;
    constexpr uint32_t kN2 = 0xBBB2u;
    constexpr size_t kSize = 220000;

    auto snap = MakeSnapshot(300, kSize, 0, 555u);
    WL::Host host;
    WL::Client c1;
    WL::Client c2;
    c1.Start(1, kN1, 1, 200, 0);
    c2.Start(2, kN2, 1, 250, 0);

    int sent1 = 0;
    int sent2 = 0;
    uint64_t first10_c1 = 0;
    uint64_t first10_c2 = 0;
    uint64_t both_done = 0;

    for (uint64_t now = 0; now < 10000; now += 16) {
        c1.Service(now, [&](const void* data, int size) {
            host.OnPacket(kC1, 1, kN1, data, static_cast<size_t>(size), now);
        });
        c2.Service(now, [&](const void* data, int size) {
            host.OnPacket(kC2, 2, kN2, data, static_cast<size_t>(size), now);
        });
        if (host.Wanted(now)) {
            CHECK(host.WantedTick(now) == 250);
            host.Provide(snap, now);
        }
        host.Service(now, [&](uint64_t to, const void* data, int size) {
            if (to == kC1) {
                ++sent1;
                if (sent1 == 10)
                    first10_c1 = now;
                c1.OnPacket(data, static_cast<size_t>(size), now);
            } else if (to == kC2) {
                ++sent2;
                if (sent2 == 10)
                    first10_c2 = now;
                c2.OnPacket(data, static_cast<size_t>(size), now);
            }
        });
        if (c1.complete() && c2.complete()) {
            both_done = now;
            break;
        }
    }

    CHECK(c1.complete());
    CHECK(c2.complete());
    CHECK(c1.data() == snap->data);
    CHECK(c2.data() == snap->data);
    CHECK(first10_c1 == first10_c2);
    CHECK(both_done < 2500);
    (void)kHostId;
}

static void TestRateLimit() {
    constexpr uint64_t kC1 = 101;
    constexpr uint64_t kC2 = 102;
    constexpr uint32_t kN1 = 11u;
    constexpr uint32_t kN2 = 22u;
    constexpr size_t kSize = 400000;

    auto snap = MakeSnapshot(100, kSize, 0, 88u);
    WL::Host host;
    WL::Client c1;
    WL::Client c2;
    c1.Start(1, kN1, 1, 50, 0);
    c2.Start(2, kN2, 1, 50, 0);

    uint64_t total_bytes = 0;
    for (uint64_t now = 0; now < 4000; now += 16) {
        c1.Service(now, [&](const void* data, int size) {
            host.OnPacket(kC1, 1, kN1, data, static_cast<size_t>(size), now);
        });
        c2.Service(now, [&](const void* data, int size) {
            host.OnPacket(kC2, 2, kN2, data, static_cast<size_t>(size), now);
        });
        if (host.Wanted(now))
            host.Provide(snap, now);
        host.Service(now, [&](uint64_t to, const void* data, int size) {
            total_bytes += static_cast<uint64_t>(size);
            if (to == kC1)
                c1.OnPacket(data, static_cast<size_t>(size), now);
            else if (to == kC2)
                c2.OnPacket(data, static_cast<size_t>(size), now);
        });
        double limit = static_cast<double>(WL::kBurst) +
                       static_cast<double>(now) * (static_cast<double>(WL::kBytesPerSecond) / 1000.0);
        CHECK(static_cast<double>(total_bytes) <= limit + 1.0);
        if (c1.complete() && c2.complete())
            break;
    }
    CHECK(c1.complete() && c2.complete());
}

static void TestSnapshotReuse() {
    WL::Host host;
    auto snap = MakeSnapshot(100, 10000, 1000, 12u);

    auto w1 = MakeWantPacket(1, 0x1u, 1, 80);
    CHECK(host.OnPacket(10, 1, 0x1u, w1.data(), w1.size(), 1000));
    CHECK(host.Wanted(1000));
    host.Provide(snap, 1000);
    CHECK(!host.Wanted(1000));

    // Young snapshot (age 500 < 1000) and tick 100 >= played 90 -> reused immediately.
    auto w2 = MakeWantPacket(2, 0x2u, 1, 90);
    CHECK(host.OnPacket(20, 2, 0x2u, w2.data(), w2.size(), 1500));
    CHECK(!host.Wanted(1500));

    // Young snapshot, but tick 100 < played 101 -> NOT reused.
    auto w3 = MakeWantPacket(3, 0x3u, 1, 101);
    CHECK(host.OnPacket(30, 3, 0x3u, w3.data(), w3.size(), 1500));
    CHECK(host.Wanted(1500));
    CHECK(host.WantedTick(1500) == 101);

    // Old snapshot (age 1000 >= kReuseMs) -> NOT reused.
    WL::Host host2;
    CHECK(host2.OnPacket(10, 1, 0x1u, w1.data(), w1.size(), 1000));
    host2.Provide(snap, 1000);
    CHECK(host2.OnPacket(20, 2, 0x2u, w2.data(), w2.size(), 2000));
    CHECK(host2.Wanted(2000));
}

static void TestOldRequestIgnored() {
    WL::Host host;
    auto w_new = MakeWantPacket(1, 0x55u, 10, 50);
    auto w_old = MakeWantPacket(1, 0x55u, 9, 40);
    CHECK(host.OnPacket(10, 1, 0x55u, w_new.data(), w_new.size(), 100));
    CHECK(!host.OnPacket(10, 1, 0x55u, w_old.data(), w_old.size(), 110));
    CHECK(host.WantedTick(110) == 50);

    // Wrap-around check: request 2 is newer than 0xFFFFFFFF.
    WL::Host wrap_host;
    auto w_pre = MakeWantPacket(1, 0x55u, 0xFFFFFFFEu, 10);
    auto w_post = MakeWantPacket(1, 0x55u, 2u, 20);
    auto w_late = MakeWantPacket(1, 0x55u, 0xFFFFFFFFu, 15);
    CHECK(wrap_host.OnPacket(10, 1, 0x55u, w_pre.data(), w_pre.size(), 100));
    CHECK(wrap_host.OnPacket(10, 1, 0x55u, w_post.data(), w_post.size(), 110));
    CHECK(!wrap_host.OnPacket(10, 1, 0x55u, w_late.data(), w_late.size(), 120));
    CHECK(wrap_host.WantedTick(120) == 20);

    // Client ignores late chunk from old request id.
    WL::Client client;
    client.Start(1, 0x55u, 10, 50, 100);
    WL::Info info = MakeInfo(100, 100, 999);
    uint8_t data[10]{};
    auto old_chunk = MakeChunkPacket(0x55u, 9, info, 10, 0, 1, data, 10);
    client.OnPacket(old_chunk.data(), old_chunk.size(), 120);
    CHECK(client.received() == 0);
    CHECK(client.expected() == 0);
}

static void TestMalformedPackets() {
    WL::Client client;
    client.Start(1, 0xAAu, 7, 10, 0);
    WL::Info info = MakeInfo(20, 2000, 0x1234ULL);
    uint8_t payload[WL::kChunk]{};
    std::memset(payload, 0x42, sizeof(payload));

    // Short / null.
    client.OnPacket(nullptr, 100, 0);
    client.OnPacket(payload, 3, 0);
    client.OnPacket(payload, sizeof(WL::Chunk) - 1, 0);
    CHECK(client.received() == 0);

    // Wrong count (should be 2 for 1500 bytes).
    auto bad_count = MakeChunkPacket(0xAAu, 7, info, 1500, 0, 3, payload, WL::kChunk);
    client.OnPacket(bad_count.data(), bad_count.size(), 0);
    CHECK(client.received() == 0);

    // Index >= count.
    auto bad_idx = MakeChunkPacket(0xAAu, 7, info, 1500, 2, 2, payload, 400);
    client.OnPacket(bad_idx.data(), bad_idx.size(), 0);
    CHECK(client.received() == 0);

    // Wrong chunk size.
    auto bad_size = MakeChunkPacket(0xAAu, 7, info, 1500, 0, 2, payload, 1000);
    client.OnPacket(bad_size.data(), bad_size.size(), 0);
    CHECK(client.received() == 0);

    // Zero total / too large total.
    auto bad_zero = MakeChunkPacket(0xAAu, 7, info, 0, 0, 1, payload, 0);
    client.OnPacket(bad_zero.data(), bad_zero.size(), 0);
    auto bad_big = MakeChunkPacket(0xAAu, 7, info, static_cast<uint32_t>(WL::kMaxBytes + 1), 0,
                                   WL::kMaxChunks, payload, WL::kChunk);
    client.OnPacket(bad_big.data(), bad_big.size(), 0);
    CHECK(client.received() == 0);

    // First valid chunk accepted.
    auto good0 = MakeChunkPacket(0xAAu, 7, info, 1500, 0, 2, payload, WL::kChunk);
    client.OnPacket(good0.data(), good0.size(), 0);
    CHECK(client.received() == 1);
    CHECK(client.expected() == 2);

    // Duplicate ignored.
    client.OnPacket(good0.data(), good0.size(), 10);
    CHECK(client.received() == 1);

    // Changed info or total ignored.
    WL::Info other_info = info;
    other_info.seed ^= 1u;
    auto bad_info = MakeChunkPacket(0xAAu, 7, other_info, 1500, 1, 2, payload, 400);
    client.OnPacket(bad_info.data(), bad_info.size(), 20);
    CHECK(client.received() == 1);

    auto bad_total = MakeChunkPacket(0xAAu, 7, info, 1600, 1, 2, payload, 500);
    client.OnPacket(bad_total.data(), bad_total.size(), 20);
    CHECK(client.received() == 1);

    // Valid second chunk completes transfer.
    auto good1 = MakeChunkPacket(0xAAu, 7, info, 1500, 1, 2, payload, 400);
    client.OnPacket(good1.data(), good1.size(), 30);
    CHECK(client.complete());
}

static void TestWrongNonceAndClient() {
    WL::Host host;
    auto w = MakeWantPacket(1, 0x1111u, 1, 10);
    CHECK(!host.OnPacket(10, 2, 0x1111u, w.data(), w.size(), 0));
    CHECK(!host.OnPacket(10, 1, 0x2222u, w.data(), w.size(), 0));
    CHECK(!host.OnPacket(10, 0, 0x1111u, w.data(), w.size(), 0));
    CHECK(!host.OnPacket(10, WL::kMaxClients, 0x1111u, w.data(), w.size(), 0));
    CHECK(!host.Busy());
    CHECK(host.OnPacket(10, 1, 0x1111u, w.data(), w.size(), 0));
    CHECK(host.Busy());
    auto w7 = MakeWantPacket(7, 0x1117u, 1, 10);
    CHECK(host.OnPacket(70, 7, 0x1117u, w7.data(), w7.size(), 0));
    CHECK((host.Clients(0) & (1u << 7)) != 0);
}

static void TestTooLargeAndRefuse() {
    WL::Host host;
    WL::Client client;
    client.Start(1, 0x77u, 1, 10, 0);
    client.Service(0, [&](const void* data, int size) {
        CHECK(host.OnPacket(10, 1, 0x77u, data, static_cast<size_t>(size), 0));
    });
    auto huge = std::make_shared<WL::Snapshot>();
    huge->data.resize(WL::kMaxBytes + 1, 0);
    host.Provide(huge, 0);
    CHECK(!host.Wanted(0));

    int refuse_count = 0;
    for (uint64_t now = 0; now < 350; now += 16) {
        client.Service(now, [&](const void* data, int size) {
            host.OnPacket(10, 1, 0x77u, data, static_cast<size_t>(size), now);
        });
        host.Service(now, [&](uint64_t, const void* data, int size) {
            ++refuse_count;
            client.OnPacket(data, static_cast<size_t>(size), now);
        });
    }
    CHECK(client.refused());
    CHECK(refuse_count >= 1);

    // Explicit Refuse() also refuses a waiting request and sends periodically.
    WL::Host h2;
    WL::Client c2;
    c2.Start(1, 0x88u, 1, 10, 0);
    c2.Service(0, [&](const void* data, int size) {
        CHECK(h2.OnPacket(10, 1, 0x88u, data, static_cast<size_t>(size), 0));
    });
    h2.Refuse(5, 0);
    int r2 = 0;
    for (uint64_t now = 0; now < 350; now += 50) {
        h2.Service(now, [&](uint64_t, const void* data, int size) {
            ++r2;
            c2.OnPacket(data, static_cast<size_t>(size), now);
        });
    }
    CHECK(c2.refused());
    CHECK(r2 >= 3);
}

static void TestForgetReleasesSnapshot() {
    WL::Host host;
    auto snap = MakeSnapshot(100, 50000, 0, 5u);
    auto w = MakeWantPacket(1, 0x99u, 1, 50);
    CHECK(host.OnPacket(10, 1, 0x99u, w.data(), w.size(), 0));
    host.Provide(snap, 0);
    CHECK(snap.use_count() == 2);

    host.Service(WL::kForgetMs - 1, [&](uint64_t, const void*, int) {});
    CHECK(snap.use_count() == 2);

    host.Service(WL::kForgetMs, [&](uint64_t, const void*, int) {});
    CHECK(snap.use_count() == 1);
    CHECK(!host.Busy());
}

// The line is dead for longer than the host remembers a client, and comes back while the client still waits.
static void TestLineBackAfterForget() {
    WL::Host host;
    WL::Client client;
    auto first = MakeSnapshot(100, 300000, 0, 1u);
    auto second = MakeSnapshot(190, 290000, 4000, 2u);
    client.Start(1, 0x55u, 1, 90, 0);
    int provided = 0;
    for (uint64_t now = 0; now < 8000 && !client.complete(); now += 16) {
        const bool cut = now >= 300 && now < 300 + WL::kForgetMs + 500;
        client.Service(now, [&](const void* data, int size) {
            if (!cut)
                host.OnPacket(10, 1, 0x55u, data, static_cast<size_t>(size), now);
        });
        if (host.Wanted(now)) {
            host.Provide(provided == 0 ? first : second, now);
            ++provided;
        }
        host.Service(now, [&](uint64_t, const void* data, int size) {
            if (!cut)
                client.OnPacket(data, static_cast<size_t>(size), now);
        });
        if (now == 288)
            CHECK(client.received() > 0 && !client.complete());
    }
    CHECK(provided == 2);
    CHECK(client.complete());
    CHECK(client.info().tick == 190);
    CHECK(client.data() == second->data);
}

static void TestClientStop() {
    WL::Host host;
    WL::Client client;
    client.Start(1, 0x123u, 1, 10, 0);
    client.Service(0, [&](const void* data, int size) {
        CHECK(host.OnPacket(10, 1, 0x123u, data, static_cast<size_t>(size), 0));
    });
    CHECK(host.Busy());

    client.Stop(100);
    int done_sends = 0;
    for (uint64_t now = 100; now <= 1000; now += 20) {
        client.Service(now, [&](const void* data, int size) {
            WL::Want w{};
            std::memcpy(&w, data, sizeof(w));
            CHECK((w.flags & WL::kWantDone) != 0);
            ++done_sends;
            host.OnPacket(10, 1, 0x123u, data, static_cast<size_t>(size), now);
        });
    }
    CHECK(done_sends == 3);
    CHECK(!host.Busy());
}

static void TestClockJumps() {
    WL::Host host;
    auto snap = MakeSnapshot(100, 200000, 0, 42u);
    auto w = MakeWantPacket(1, 0x321u, 1, 50);
    CHECK(host.OnPacket(10, 1, 0x321u, w.data(), w.size(), 1000));
    host.Provide(snap, 1000);

    uint64_t bytes = 0;
    // Establish clock, jump forward by 10 seconds -> tokens must still be capped at kBurst.
    host.Service(1000, [&](uint64_t, const void*, int size) { bytes += static_cast<uint64_t>(size); });
    CHECK(bytes <= WL::kBurst);

    bytes = 0;
    host.OnPacket(10, 1, 0x321u, w.data(), w.size(), 11000);
    host.Provide(snap, 11000);
    host.Service(11000, [&](uint64_t, const void*, int size) { bytes += static_cast<uint64_t>(size); });
    CHECK(bytes > 0 && bytes <= WL::kBurst);
}

static void TestPackAndHash() {
    // Hash differs for a single flipped bit in head, middle, and tail.
    std::vector<uint8_t> hdata(1027, 0x5A);
    uint64_t base = Pack::Hash(hdata.data(), hdata.size());
    for (size_t pos : {size_t{0}, size_t{512}, size_t{1026}}) {
        hdata[pos] ^= 1u;
        CHECK(Pack::Hash(hdata.data(), hdata.size()) != base);
        hdata[pos] ^= 1u;
        CHECK(Pack::Hash(hdata.data(), hdata.size()) == base);
    }

    if (!Pack::Available()) {
        std::puts("WorldLink tests: Pack unavailable (skipping cabinet.dll round-trip)");
        return;
    }

    constexpr size_t kBig = 12 * 1024 * 1024;
    std::vector<uint8_t> raw(kBig, 0);
    for (size_t i = 0; i < kBig; i += 257)
        raw[i] = static_cast<uint8_t>((i * 37) & 0xFF);

    std::vector<uint8_t> packed;
    CHECK(Pack::Pack(raw.data(), raw.size(), packed));
    CHECK(!packed.empty());
    CHECK(packed.size() < raw.size());

    std::vector<uint8_t> unpacked(kBig, 0xCC);
    CHECK(Pack::Unpack(packed.data(), packed.size(), unpacked.data(), unpacked.size()));
    CHECK(unpacked == raw);

    // Wrong out_size must fail without crashing.
    CHECK(!Pack::Unpack(packed.data(), packed.size(), unpacked.data(), kBig - 1));
    std::vector<uint8_t> bigger(kBig + 16, 0);
    CHECK(!Pack::Unpack(packed.data(), packed.size(), bigger.data(), bigger.size()));

    // Corrupted input must fail without crashing.
    std::vector<uint8_t> corrupt = packed;
    corrupt[corrupt.size() / 2] ^= 0xFFu;
    corrupt[0] ^= 0xAAu;
    CHECK(!Pack::Unpack(corrupt.data(), corrupt.size(), unpacked.data(), unpacked.size()));
}

static void TestOldTickAndTickZeroWithPlayedZero() {
    constexpr uint64_t kClientId = 2;
    constexpr uint32_t kNonce = 0x55AA1122u;

    for (int32_t tick : {int32_t{50000}, int32_t{0}}) {
        auto snap = MakeSnapshot(tick, 50000, 0, static_cast<uint32_t>(tick + 17));
        WL::Host host(WL::kSaveMagic);
        WL::Client client(WL::kSaveMagic);
        client.Start(1, kNonce, 1, 0, 0);

        for (uint64_t now = 0; now < 5000 && !client.complete(); now += 16) {
            client.Service(now, [&](const void* data, int size) {
                CHECK(WL::IsPacket(data, static_cast<size_t>(size), WL::kSaveMagic));
                CHECK(host.OnPacket(kClientId, 1, kNonce, data, static_cast<size_t>(size), now));
            });
            if (host.Wanted(now)) {
                CHECK(host.WantedTick(now) == 0);
                host.Provide(snap, now);
            }
            host.Service(now, [&](uint64_t, const void* data, int size) {
                client.OnPacket(data, static_cast<size_t>(size), now);
            });
        }
        CHECK(client.complete());
        CHECK(client.info().tick == tick);
        CHECK(client.data() == snap->data);
    }
}

static void TestReadyRetriesAndAttemptMismatch() {
    constexpr uint64_t kClientId = 2;
    constexpr uint32_t kNonce = 0x42424242u;
    constexpr uint32_t kAttempt = 77u;

    auto snap = MakeSnapshot(120, 20000, 0, 99u);
    const_cast<WL::Snapshot*>(snap.get())->info.attempt = kAttempt;

    WL::Host host(WL::kSaveMagic);
    WL::Client client(WL::kSaveMagic);
    client.Start(1, kNonce, 1, 0, 0);

    uint64_t now = 0;
    for (; now < 5000 && !client.complete(); now += 16) {
        client.Service(now, [&](const void* data, int size) {
            host.OnPacket(kClientId, 1, kNonce, data, static_cast<size_t>(size), now);
        });
        if (host.Wanted(now))
            host.Provide(snap, now);
        host.Service(now, [&](uint64_t, const void* data, int size) {
            client.OnPacket(data, static_cast<size_t>(size), now);
        });
    }
    CHECK(client.complete());
    CHECK(!host.Ready(1, kAttempt, now));

    // Without SetReady a complete client sends nothing.
    int sent_without_ready = 0;
    for (uint64_t t = now; t < now + 500; t += 16) {
        client.Service(t, [&](const void*, int) { ++sent_without_ready; });
    }
    CHECK(sent_without_ready == 0);

    // Ready with another attempt number must not count.
    client.SetReady(kAttempt + 1);
    now += 500;
    for (uint64_t t = now; t < now + 400; t += 16) {
        client.Service(t, [&](const void* data, int size) {
            host.OnPacket(kClientId, 1, kNonce, data, static_cast<size_t>(size), t);
        });
    }
    CHECK(!host.Ready(1, kAttempt, now + 400));
    CHECK(!host.Ready(1, kAttempt + 1, now + 400));

    // Correct attempt: drop the first two ready packets; host still learns it.
    client.SetReady(kAttempt);
    int dropped = 0;
    now += 400;
    for (uint64_t t = now; t < now + 800; t += 16) {
        client.Service(t, [&](const void* data, int size) {
            if (dropped < 2) {
                ++dropped;
                return;
            }
            host.OnPacket(kClientId, 1, kNonce, data, static_cast<size_t>(size), t);
        });
    }
    CHECK(dropped == 2);
    CHECK(host.Ready(1, kAttempt, now + 800));
    CHECK(!host.Ready(1, 0, now + 800));
}

static void TestRefuseAfterCompleteAndHostReset() {
    constexpr uint64_t kClientId = 2;
    constexpr uint32_t kNonce = 0x33333333u;
    constexpr uint32_t kAttempt = 12u;

    auto snap = MakeSnapshot(50, 10000, 0, 55u);
    const_cast<WL::Snapshot*>(snap.get())->info.attempt = kAttempt;

    WL::Host host(WL::kSaveMagic);
    WL::Client client(WL::kSaveMagic);
    client.Start(1, kNonce, 1, 0, 0);

    uint64_t now = 0;
    for (; now < 5000 && !client.complete(); now += 16) {
        client.Service(now, [&](const void* data, int size) {
            host.OnPacket(kClientId, 1, kNonce, data, static_cast<size_t>(size), now);
        });
        if (host.Wanted(now))
            host.Provide(snap, now);
        host.Service(now, [&](uint64_t, const void* data, int size) {
            client.OnPacket(data, static_cast<size_t>(size), now);
        });
    }
    CHECK(client.complete());
    client.SetReady(kAttempt);
    now += WL::kWantMs;
    client.Service(now, [&](const void* data, int size) {
        host.OnPacket(kClientId, 1, kNonce, data, static_cast<size_t>(size), now);
    });
    CHECK(host.Ready(1, kAttempt, now));

    // Host resets (attempt cancelled), then refuses the next Want from the already-complete client.
    host.Reset();
    CHECK(!host.Ready(1, kAttempt, now));
    now += WL::kWantMs;
    client.Service(now, [&](const void* data, int size) {
        CHECK(host.OnPacket(kClientId, 1, 0, data, static_cast<size_t>(size), now));
    });
    host.Refuse(3, now);
    host.Service(now, [&](uint64_t, const void* data, int size) {
        client.OnPacket(data, static_cast<size_t>(size), now);
    });
    CHECK(client.refused());
}

static void TestDifferentMagicsIgnored() {
    auto snap = MakeSnapshot(10, 5000, 0, 7u);
    WL::Host repair_host(WL::kMagic);
    WL::Client repair_client(WL::kMagic);
    WL::Host save_host(WL::kSaveMagic);
    WL::Client save_client(WL::kSaveMagic);

    repair_client.Start(1, 0x11u, 1, 0, 0);
    save_client.Start(1, 0x22u, 1, 0, 0);

    repair_client.Service(0, [&](const void* data, int size) {
        CHECK(WL::IsPacket(data, static_cast<size_t>(size), WL::kMagic));
        CHECK(!WL::IsPacket(data, static_cast<size_t>(size), WL::kSaveMagic));
        CHECK(!save_host.OnPacket(10, 1, 0x11u, data, static_cast<size_t>(size), 0));
        CHECK(repair_host.OnPacket(10, 1, 0x11u, data, static_cast<size_t>(size), 0));
    });
    save_client.Service(0, [&](const void* data, int size) {
        CHECK(WL::IsPacket(data, static_cast<size_t>(size), WL::kSaveMagic));
        CHECK(!WL::IsPacket(data, static_cast<size_t>(size), WL::kMagic));
        CHECK(!repair_host.OnPacket(10, 1, 0x22u, data, static_cast<size_t>(size), 0));
        CHECK(save_host.OnPacket(10, 1, 0x22u, data, static_cast<size_t>(size), 0));
    });

    repair_host.Provide(snap, 0);
    repair_host.Service(0, [&](uint64_t, const void* data, int size) {
        save_client.OnPacket(data, static_cast<size_t>(size), 0);
        repair_client.OnPacket(data, static_cast<size_t>(size), 0);
    });
    CHECK(save_client.received() == 0);
    CHECK(repair_client.received() > 0);
}

static void TestNonceExpectedZero() {
    WL::Host host(WL::kSaveMagic);
    auto w_zero = MakeWantPacket(1, 0u, 1, 0);
    w_zero[0] = static_cast<uint8_t>(WL::kSaveMagic & 0xFF);
    w_zero[1] = static_cast<uint8_t>((WL::kSaveMagic >> 8) & 0xFF);
    w_zero[2] = static_cast<uint8_t>((WL::kSaveMagic >> 16) & 0xFF);
    w_zero[3] = static_cast<uint8_t>((WL::kSaveMagic >> 24) & 0xFF);
    CHECK(!host.OnPacket(10, 1, 0u, w_zero.data(), w_zero.size(), 0));

    auto snap = MakeSnapshot(25, 3000, 0, 11u);
    WL::Client client(WL::kSaveMagic);
    client.Start(1, 0xDEADBEEFu, 1, 0, 0);
    for (uint64_t now = 0; now < 5000 && !client.complete(); now += 16) {
        client.Service(now, [&](const void* data, int size) {
            CHECK(host.OnPacket(10, 1, 0u, data, static_cast<size_t>(size), now));
        });
        if (host.Wanted(now))
            host.Provide(snap, now);
        host.Service(now, [&](uint64_t, const void* data, int size) {
            client.OnPacket(data, static_cast<size_t>(size), now);
        });
    }
    CHECK(client.complete());
    CHECK(client.data() == snap->data);
}

struct BottleneckPacket {
    double deliver_at = 0.0;
    double sent_at = 0.0;
    int kind = 0; // 0 = world link, 1 = tick
    uint64_t to = 0;
    std::vector<uint8_t> bytes;
};

struct BottleneckResult {
    const char* name = "";
    int clients = 0;
    int completed = 0;
    uint64_t done_ms = 0;
    uint64_t limit_ms = 0;
    double tick_p95_ms = 0.0;
    double tick_max_ms = 0.0;
    uint64_t ticks_sent = 0;
    uint64_t ticks_lost = 0;
    double tick_loss_pct = 0.0;
    uint64_t wl_sent = 0;
    uint64_t wl_lost = 0;
};

static BottleneckResult RunBottleneckCase(const char* name, int num_clients, double rate_kbps,
                                          double drop_prob, double jitter_ms, uint64_t limit_ms, uint32_t seed,
                                          bool yields) {
    constexpr size_t kSize = 700000;
    constexpr double kOneWayMs = 40.0;
    constexpr double kBufferMs = 200.0;
    constexpr double kTickIntervalMs = 1000.0 / 90.0;
    constexpr double kBgIntervalMs = 1000.0 / (900000.0 / 8.0 / 200.0);

    auto snap = MakeSnapshot(1000, kSize, 0, seed * 17u + 3u);
    WL::Host host(WL::kMagic, yields);
    WL::Client clients[3];
    for (int i = 0; i < num_clients; ++i)
        clients[i].Start(static_cast<uint8_t>(i + 1), 0x1000u + static_cast<uint32_t>(i), 1, 900, 0);

    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> uni(0.0, 1.0);
    auto way = [&] { return kOneWayMs + (jitter_ms > 0.0 ? uni(rng) * jitter_ms : 0.0); };

    double busy_until = 0.0;
    std::vector<BottleneckPacket> forward;
    std::vector<BottleneckPacket> back;
    std::vector<double> tick_delays;
    uint64_t ticks_sent = 0;
    uint64_t ticks_lost = 0;
    uint64_t wl_sent = 0;
    uint64_t wl_lost = 0;

    auto send_forward = [&](double now_ms, int kind, uint64_t to, const void* data, int size) {
        if (kind == 1)
            ++ticks_sent;
        else if (kind == 0)
            ++wl_sent;

        if (drop_prob > 0.0 && uni(rng) < drop_prob) {
            if (kind == 1)
                ++ticks_lost;
            else if (kind == 0)
                ++wl_lost;
            return;
        }

        double deliver_at = now_ms + way();
        if (rate_kbps > 0.0) {
            double bytes_per_ms = rate_kbps / 8.0;
            double tx_ms = static_cast<double>(size) / bytes_per_ms;
            double start = (std::max)(now_ms, busy_until);
            double wait = start - now_ms;
            if (wait + tx_ms > kBufferMs) {
                if (kind == 1)
                    ++ticks_lost;
                else if (kind == 0)
                    ++wl_lost;
                return;
            }
            busy_until = start + tx_ms;
            deliver_at = busy_until + way();
        }

        BottleneckPacket pkt;
        pkt.deliver_at = deliver_at;
        pkt.sent_at = now_ms;
        pkt.kind = kind;
        pkt.to = to;
        if (data && size > 0) {
            const auto* raw = static_cast<const uint8_t*>(data);
            pkt.bytes.assign(raw, raw + size);
        }
        forward.push_back(std::move(pkt));
    };

    double next_tick = 0.0;
    double next_bg = 0.0;
    bool provided = false;
    uint64_t done_ms = limit_ms;

    for (uint64_t now = 0; now <= limit_ms; ++now) {
        double now_ms = static_cast<double>(now);

        // Deliver return Wants (delay only).
        size_t w = 0;
        for (size_t i = 0; i < back.size(); ++i) {
            if (now % 16 == 0 && back[i].deliver_at <= now_ms) {
                int c = static_cast<int>(back[i].to);
                host.OnPacket(static_cast<uint64_t>(c + 1), c, 0x1000u + static_cast<uint32_t>(c - 1),
                              back[i].bytes.data(), back[i].bytes.size(), now);
            } else {
                if (w != i)
                    back[w] = std::move(back[i]);
                ++w;
            }
        }
        back.resize(w);

        // Deliver forward packets.
        w = 0;
        for (size_t i = 0; i < forward.size(); ++i) {
            if (forward[i].deliver_at <= now_ms && (forward[i].kind != 0 || now % 16 == 7)) {
                if (forward[i].kind == 1) {
                    tick_delays.push_back(forward[i].deliver_at - forward[i].sent_at);
                } else if (forward[i].kind == 0) {
                    int c = static_cast<int>(forward[i].to) - 1;
                    clients[c].OnPacket(forward[i].bytes.data(), forward[i].bytes.size(), now);
                }
            } else {
                if (w != i)
                    forward[w] = std::move(forward[i]);
                ++w;
            }
        }
        forward.resize(w);

        // Background gameplay traffic sharing the host's upload line.
        while (next_tick <= now_ms) {
            send_forward(now_ms, 1, 0, nullptr, 1100);
            next_tick += kTickIntervalMs;
        }
        while (next_bg <= now_ms) {
            send_forward(now_ms, 2, 0, nullptr, 200);
            next_bg += kBgIntervalMs;
        }

        if (now % 16 == 0) {
            for (int i = 0; i < num_clients; ++i) {
                clients[i].Service(now, [&](const void* data, int size) {
                    if (drop_prob > 0.0 && uni(rng) < drop_prob)
                        return;
                    BottleneckPacket pkt;
                    pkt.deliver_at = now_ms + way();
                    pkt.sent_at = now_ms;
                    pkt.kind = 0;
                    pkt.to = static_cast<uint64_t>(i + 1);
                    const auto* raw = static_cast<const uint8_t*>(data);
                    pkt.bytes.assign(raw, raw + size);
                    back.push_back(std::move(pkt));
                });
            }
            if (!provided && host.Wanted(now)) {
                host.Provide(snap, now);
                provided = true;
            }
            host.Service(now, [&](uint64_t to, const void* data, int size) {
                send_forward(now_ms, 0, to - 1, data, size);
            });
        }

        int done_count = 0;
        for (int i = 0; i < num_clients; ++i) {
            if (clients[i].complete())
                ++done_count;
        }
        if (done_count == num_clients) {
            done_ms = now;
            break;
        }
    }

    BottleneckResult res;
    res.name = name;
    res.clients = num_clients;
    res.done_ms = done_ms;
    res.limit_ms = limit_ms;
    res.ticks_sent = ticks_sent;
    res.ticks_lost = ticks_lost;
    res.wl_sent = wl_sent;
    res.wl_lost = wl_lost;
    res.tick_loss_pct = ticks_sent > 0 ? (static_cast<double>(ticks_lost) * 100.0 / static_cast<double>(ticks_sent)) : 0.0;
    if (!tick_delays.empty()) {
        std::sort(tick_delays.begin(), tick_delays.end());
        size_t idx = (tick_delays.size() - 1) * 95 / 100;
        res.tick_p95_ms = tick_delays[idx];
        res.tick_max_ms = tick_delays.back();
    }
    for (int i = 0; i < num_clients; ++i) {
        if (clients[i].complete()) {
            CHECK(clients[i].data() == snap->data);
            ++res.completed;
        }
    }

    std::printf("%s: done=%llu/%llums clients=%d/%d tick_p95=%.1fms tick_max=%.1fms tick_loss=%.2f%% (%llu/%llu) wl_loss=%llu/%llu\n",
                res.name,
                static_cast<unsigned long long>(res.done_ms),
                static_cast<unsigned long long>(res.limit_ms),
                res.completed, res.clients,
                res.tick_p95_ms, res.tick_max_ms,
                res.tick_loss_pct,
                static_cast<unsigned long long>(res.ticks_lost),
                static_cast<unsigned long long>(res.ticks_sent),
                static_cast<unsigned long long>(res.wl_lost),
                static_cast<unsigned long long>(res.wl_sent));
    return res;
}

static void TestBottlenecks() {
    struct Case { const char* name; int clients; double kbps, loss, jitter; uint64_t limit_ms; bool ticks; bool yields = true; };
    const Case cases[] = {
        {"10 Mbit/s", 1, 10000, 0, 0, 3500, true},
        {"3 Mbit/s", 1, 3000, 0, 0, 12000, true},
        {"3 Mbit/s, 3 clients", 3, 3000, 0, 0, 30000, true},
        {"2.2 Mbit/s", 1, 2200, 0, 0, 25000, true},
        {"5 % loss", 1, 0, 0.05, 0, 5000, false},
        // A line that only jitters is no slow line.
        {"10 Mbit/s, jitter 30", 1, 10000, 0, 30, 4000, false},
        {"10 Mbit/s, jitter 80", 1, 10000, 0.02, 80, 6000, false},
        {"10 Mbit/s, jitter 80, 3 clients", 3, 10000, 0.02, 80, 10000, false},
        {"3 Mbit/s, jitter 30", 1, 3000, 0, 30, 15000, false},
        // Everybody waits for a save to resume: faster, whatever that does to the ticks.
        {"3 Mbit/s, 3 clients, resume", 3, 3000, 0, 0, 14000, false, false},
    };
    bool good = true;
    for (const Case& c : cases) {
        const uint32_t seeds = c.loss > 0.0 || c.jitter > 0.0 ? 3 : 1;
        for (uint32_t seed = 1; seed <= seeds; ++seed) {
            auto r = RunBottleneckCase(c.name, c.clients, c.kbps, c.loss, c.jitter, c.limit_ms, seed, c.yields);
            good = good && r.completed == r.clients && (!c.ticks || (r.tick_p95_ms < 190.0 && r.tick_loss_pct <= 2.0));
        }
    }
    CHECK(good);
}

int main() {
    TestCleanTransfer();
    TestLossyTransfer();
    TestTwoClientsShareBandwidth();
    TestRateLimit();
    TestSnapshotReuse();
    TestOldRequestIgnored();
    TestMalformedPackets();
    TestWrongNonceAndClient();
    TestTooLargeAndRefuse();
    TestForgetReleasesSnapshot();
    TestLineBackAfterForget();
    TestClientStop();
    TestClockJumps();
    TestPackAndHash();
    TestOldTickAndTickZeroWithPlayedZero();
    TestReadyRetriesAndAttemptMismatch();
    TestRefuseAfterCompleteAndHostReset();
    TestDifferentMagicsIgnored();
    TestNonceExpectedZero();
    TestBottlenecks();
    std::puts("world_link_test: PASS");
    return 0;
}
