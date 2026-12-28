#include "mcc/online/TickLink.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

#define CHECK(expr)                                                                 \
    do {                                                                            \
        if (!(expr)) {                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);    \
            std::exit(1);                                                           \
        }                                                                           \
    } while (0)

namespace Link = MCC::Online::TickLink;

static Link::Tick MakeTick(int index) {
    Link::Tick t{};
    for (size_t i = 0; i < sizeof(t.actions); ++i)
        t.actions[i] = static_cast<uint8_t>((index * 31 + static_cast<int>(i) * 17) & 0xFF);
    t.state = (index % 17 == 0) ? 1 : 0;
    t.index = index;
    t.seed = static_cast<uint32_t>(index * 2654435761u ^ 0xA5A5A5A5u);
    if (index % 3 == 0) {
        t.mask = 4;
        for (size_t i = 0; i < sizeof(t.extra[0]); ++i)
            t.extra[0][i] = static_cast<uint8_t>((index * 19 + static_cast<int>(i) * 7) & 0xFF);
    }
    return t;
}

static void FillAction(uint8_t (&out)[Link::kActionSize], uint8_t player, uint32_t seq) {
    out[0] = player;
    std::memcpy(out + 1, &seq, sizeof(seq));
    for (size_t i = 5; i < Link::kActionSize; ++i)
        out[i] = static_cast<uint8_t>((player * 53 + static_cast<int>(seq) * 13 + static_cast<int>(i)) & 0xFF);
}

static std::vector<uint8_t> BuildAck(uint8_t client, uint8_t count, uint32_t nonce, int32_t next,
                                     uint32_t seq, const std::vector<Link::Input>& inputs,
                                     uint8_t flags = 0, uint16_t backlog = 0) {
    Link::Ack ack{};
    ack.magic = Link::kMagic;
    ack.version = Link::kVersion;
    ack.kind = Link::kKindAck;
    ack.client = client;
    ack.count = count;
    ack.nonce = nonce;
    ack.next = next;
    ack.seq = seq;
    ack.inputs = static_cast<uint8_t>(inputs.size());
    ack.flags = flags;
    ack.backlog = backlog;

    std::vector<uint8_t> buf(sizeof(Link::Ack) + inputs.size() * sizeof(Link::Input));
    std::memcpy(buf.data(), &ack, sizeof(ack));
    if (!inputs.empty()) {
        std::memcpy(buf.data() + sizeof(Link::Ack), inputs.data(),
                    inputs.size() * sizeof(Link::Input));
    }
    return buf;
}

struct WirePacket {
    uint64_t deliver_at = 0;
    uint64_t from = 0;
    bool to_host = false;
    std::vector<uint8_t> bytes;
};

struct FakeNetwork {
    std::mt19937 rng;
    double drop_prob = 0.0;
    double dup_prob = 0.0;
    uint64_t min_delay = 0;
    uint64_t max_delay = 0;
    bool blackout = false;
    std::vector<WirePacket> queue;

    explicit FakeNetwork(uint32_t seed) : rng(seed) {}

    void Send(uint64_t now, uint64_t from, bool to_host, const void* data, int size) {
        if (blackout)
            return;
        std::uniform_real_distribution<double> uni(0.0, 1.0);
        std::uniform_int_distribution<uint64_t> delay(min_delay, max_delay);
        if (uni(rng) < drop_prob)
            return;

        int copies = (uni(rng) < dup_prob) ? 2 : 1;
        for (int i = 0; i < copies; ++i) {
            WirePacket pkt;
            pkt.deliver_at = now + delay(rng);
            pkt.from = from;
            pkt.to_host = to_host;
            const auto* raw = static_cast<const uint8_t*>(data);
            pkt.bytes.assign(raw, raw + size);
            queue.push_back(std::move(pkt));
        }
    }

    template<class DeliverHost, class DeliverClient>
    void Deliver(uint64_t now, DeliverHost&& on_host, DeliverClient&& on_client) {
        size_t write = 0;
        for (size_t i = 0; i < queue.size(); ++i) {
            if (queue[i].deliver_at <= now) {
                WirePacket pkt = std::move(queue[i]);
                if (pkt.to_host)
                    on_host(pkt.from, pkt.bytes.data(), pkt.bytes.size());
                else
                    on_client(pkt.bytes.data(), pkt.bytes.size());
            } else {
                if (write != i)
                    queue[write] = std::move(queue[i]);
                ++write;
            }
        }
        queue.resize(write);
    }
};

static int CountTicksInPacket(const void* data, int size) {
    if (size < static_cast<int>(sizeof(Link::Header)))
        return 0;
    Link::Header h{};
    std::memcpy(&h, data, sizeof(h));
    return h.ticks;
}

static void TestLossyLateJoin() {
    constexpr uint64_t kClientId = 0x1002;
    constexpr int kTotalTicks = 5000;
    constexpr int kClient = 2;
    constexpr int kCount = 3;
    constexpr uint64_t kJoinAtMs = 40000;
    constexpr uint64_t kStepMs = 16;

    Link::Host host;
    Link::Client client;
    client.Reset(0x11223344u, 1);

    FakeNetwork net(12345u);
    net.drop_prob = 0.30;
    net.dup_prob = 0.15;
    net.min_delay = 10;
    net.max_delay = 90;

    int pushed = 0;
    int received = 0;
    int steady_ticks_sent = 0;
    uint64_t next_tick_ms = 0;
    uint64_t caught_up_at = 0;
    bool caught_up = false;

    for (uint64_t now = 0; now <= 260000; now += kStepMs) {
        while (pushed < kTotalTicks && now >= next_tick_ms) {
            ++pushed;
            CHECK(host.Push(MakeTick(pushed)));
            next_tick_ms += (pushed % 3 == 0) ? 34 : 33;
        }

        net.Deliver(
            now,
            [&](uint64_t from, const void* data, size_t size) {
                host.OnAck(from, data, size, kCount, now);
            },
            [&](const void* data, size_t size) {
                client.OnTicks(data, size, now);
            });

        host.Service(now, true, false, [&](uint64_t, const void* data, int size) {
            if (size >= static_cast<int>(sizeof(Link::Header))) {
                Link::Header h{};
                std::memcpy(&h, data, sizeof(h));
                if (h.ticks > 0) {
                    int end = h.first + h.ticks;
                    int base = host.peer(kClient).next;
                    CHECK(end - base <= Link::kWindow);
                    if (caught_up)
                        steady_ticks_sent += h.ticks;
                }
            }
            net.Send(now, 1, false, data, size);
        });

        if (now >= kJoinAtMs) {
            client.Service(now, kClient, kCount, true, [&](const void* data, int size) {
                net.Send(now, kClientId, true, data, size);
            });
        }

        Link::Tick got{};
        while (client.Pop(got)) {
            ++received;
            Link::Tick expected = MakeTick(received);
            CHECK(std::memcmp(&got, &expected, sizeof(Link::Tick)) == 0);
        }

        if (!caught_up && pushed >= 2000 && received == pushed) {
            caught_up = true;
            caught_up_at = now;
        }
        if (received == kTotalTicks)
            break;
    }

    CHECK(pushed == kTotalTicks);
    CHECK(received == kTotalTicks);
    CHECK(client.started());
    CHECK(caught_up);
    CHECK(caught_up_at > kJoinAtMs);

    // Steady-state traffic stays bounded despite 30% loss and duplicates.
    int steady_produced = kTotalTicks - 2000;
    CHECK(steady_ticks_sent > 0);
    CHECK(steady_ticks_sent < steady_produced * 12);
}

// A jittery link lets packets overtake each other; that alone must not slow a late machine down.
static void TestNoLossCatchUpSpeed(uint64_t min_delay, uint64_t max_delay, uint64_t limit_ms) {
    constexpr uint64_t kClientId = 0x2002;
    constexpr int kBacklog = 1200;
    constexpr int kClient = 2;
    constexpr int kCount = 3;

    Link::Host host;
    Link::Client client;
    client.Reset(0xCAFEBABEu, 1);

    for (int i = 1; i <= kBacklog; ++i)
        CHECK(host.Push(MakeTick(i)));

    FakeNetwork net(23456u);
    net.min_delay = min_delay;
    net.max_delay = max_delay;

    int received = 0;
    for (uint64_t now = 0; now < limit_ms && received < kBacklog; now += 16) {
        net.Deliver(
            now,
            [&](uint64_t from, const void* data, size_t size) {
                host.OnAck(from, data, size, kCount, now);
            },
            [&](const void* data, size_t size) {
                client.OnTicks(data, size, now);
            });

        client.Service(now, kClient, kCount, true, [&](const void* data, int size) {
            net.Send(now, kClientId, true, data, size);
        });
        host.Service(now, true, false, [&](uint64_t, const void* data, int size) {
            net.Send(now, 1, false, data, size);
        });

        Link::Tick got{};
        while (client.Pop(got)) {
            ++received;
            Link::Tick expected = MakeTick(received);
            CHECK(std::memcmp(&got, &expected, sizeof(Link::Tick)) == 0);
        }
    }

    CHECK(received == kBacklog);
}

static void TestHighRttDoesNotRepeatWindow() {
    constexpr uint64_t kClientId = 0x2102;
    constexpr int kBacklog = 1200;
    constexpr int kClient = 2;
    constexpr int kCount = 3;

    Link::Host host;
    Link::Client client;
    client.Reset(0x55667788u, 1);

    for (int i = 1; i <= kBacklog; ++i)
        CHECK(host.Push(MakeTick(i)));

    FakeNetwork net(34567u);
    net.min_delay = 200;
    net.max_delay = 200; // 400 ms round trip

    int received = 0;
    int ticks_sent = 0;
    for (uint64_t now = 0; now < 20000; now += 16) {
        net.Deliver(
            now,
            [&](uint64_t from, const void* data, size_t size) {
                host.OnAck(from, data, size, kCount, now);
            },
            [&](const void* data, size_t size) {
                client.OnTicks(data, size, now);
            });

        client.Service(now, kClient, kCount, true, [&](const void* data, int size) {
            net.Send(now, kClientId, true, data, size);
        });
        host.Service(now, true, false, [&](uint64_t, const void* data, int size) {
            ticks_sent += CountTicksInPacket(data, size);
            net.Send(now, 1, false, data, size);
        });

        Link::Tick got{};
        while (client.Pop(got)) {
            ++received;
            CHECK(got.index == received);
        }

        if (received == kBacklog)
            break;
    }

    CHECK(received == kBacklog);
    CHECK(ticks_sent * 2 < kBacklog * 3); // strictly below 1.5x backlog
}

static void TestFirstTickAfterQuietSpellSentOnce() {
    constexpr uint64_t kClientId = 0x2202;
    constexpr int kClient = 2;
    constexpr int kCount = 3;

    Link::Host host;
    Link::Client client;
    client.Reset(0x13579BDFu, 1);

    for (int i = 1; i <= 5; ++i)
        CHECK(host.Push(MakeTick(i)));

    // Exchange initial ticks so the peer is caught up and idle.
    client.Service(0, kClient, kCount, true, [&](const void* data, int size) {
        CHECK(host.OnAck(kClientId, data, size, kCount, 0));
    });
    host.Service(0, true, false, [&](uint64_t, const void* data, int size) {
        CHECK(client.OnTicks(data, static_cast<size_t>(size), 0));
    });
    client.Service(16, kClient, kCount, true, [&](const void* data, int size) {
        CHECK(host.OnAck(kClientId, data, size, kCount, 16));
    });
    CHECK(host.peer(kClient).next == 6);

    // Quiet spell of several seconds with periodic keepalives.
    for (uint64_t now = 100; now <= 4000; now += 100) {
        client.Service(now, kClient, kCount, true, [&](const void* data, int size) {
            CHECK(host.OnAck(kClientId, data, size, kCount, now));
        });
        host.Service(now, true, false, [&](uint64_t, const void*, int) {});
    }

    // Push a single new tick and service twice back-to-back.
    CHECK(host.Push(MakeTick(6)));

    int first_call_ticks = 0;
    host.Service(4016, true, false, [&](uint64_t, const void* data, int size) {
        first_call_ticks += CountTicksInPacket(data, size);
    });
    CHECK(first_call_ticks == 1);

    int second_call_ticks = 0;
    host.Service(4032, true, false, [&](uint64_t, const void* data, int size) {
        second_call_ticks += CountTicksInPacket(data, size);
    });
    CHECK(second_call_ticks == 0);
}

static void TestBlackoutAndNonceRestart() {
    constexpr uint64_t kClientId = 0x3002;
    constexpr int kClient = 2;
    constexpr int kCount = 3;

    Link::Host host;
    Link::Client client;
    client.Reset(0xAAAAAAAAu, 1);

    FakeNetwork net(45678u);
    net.min_delay = 5;
    net.max_delay = 25;

    int pushed = 0;
    int received = 0;
    std::vector<uint8_t> saved_old_ack;
    std::vector<uint8_t> saved_old_ticks;

    for (uint64_t now = 0; now < 10000; now += 16) {
        if (now % 32 == 0 && pushed < 200) {
            ++pushed;
            CHECK(host.Push(MakeTick(pushed)));
        }

        net.blackout = (now >= 2000 && now < 5000);

        net.Deliver(
            now,
            [&](uint64_t from, const void* data, size_t size) {
                host.OnAck(from, data, size, kCount, now);
            },
            [&](const void* data, size_t size) {
                client.OnTicks(data, size, now);
            });

        client.Service(now, kClient, kCount, true, [&](const void* data, int size) {
            if (saved_old_ack.empty() && received >= 10) {
                const auto* raw = static_cast<const uint8_t*>(data);
                saved_old_ack.assign(raw, raw + size);
            }
            net.Send(now, kClientId, true, data, size);
        });
        host.Service(now, true, false, [&](uint64_t, const void* data, int size) {
            if (saved_old_ticks.empty() && CountTicksInPacket(data, size) > 0) {
                const auto* raw = static_cast<const uint8_t*>(data);
                saved_old_ticks.assign(raw, raw + size);
            }
            net.Send(now, 1, false, data, size);
        });

        Link::Tick got{};
        while (client.Pop(got)) {
            ++received;
            CHECK(got.index == received);
        }
    }

    CHECK(received == pushed);
    CHECK(!saved_old_ack.empty());
    CHECK(!saved_old_ticks.empty());

    // Restart client with a new nonce.
    client.Reset(0xBBBBBBBBu, 1);
    received = 0;

    // Late tick packet carrying the old nonce must be ignored by the client.
    CHECK(!client.OnTicks(saved_old_ticks.data(), saved_old_ticks.size(), 10000));
    CHECK(client.next() == 1);
    CHECK(client.waiting() == 0);

    // Send first ack with the new nonce.
    client.Service(10000, kClient, kCount, true, [&](const void* data, int size) {
        CHECK(host.OnAck(kClientId, data, size, kCount, 10000));
    });
    CHECK(host.peer(kClient).nonce == 0xBBBBBBBBu);
    CHECK(host.peer(kClient).next == 1);

    // A late ack of the old game may confuse the host for a moment, but the client's next ack must repair that.
    host.OnAck(kClientId, saved_old_ack.data(), saved_old_ack.size(), kCount, 10016);

    // Client catches up cleanly under the new nonce.
    for (uint64_t now = 10032; now < 15000; now += 16) {
        net.Deliver(
            now,
            [&](uint64_t from, const void* data, size_t size) {
                host.OnAck(from, data, size, kCount, now);
            },
            [&](const void* data, size_t size) {
                client.OnTicks(data, size, now);
            });
        client.Service(now, kClient, kCount, true, [&](const void* data, int size) {
            net.Send(now, kClientId, true, data, size);
        });
        host.Service(now, true, false, [&](uint64_t, const void* data, int size) {
            net.Send(now, 1, false, data, size);
        });
        Link::Tick got{};
        while (client.Pop(got)) {
            ++received;
            Link::Tick expected = MakeTick(received);
            CHECK(std::memcmp(&got, &expected, sizeof(Link::Tick)) == 0);
        }
        if (received == pushed)
            break;
    }
    CHECK(received == pushed);
}

static void TestMalformedPacketsAndIndexJump() {
    Link::Host host;
    Link::Client client;
    client.Reset(0x99887766u, 1);

    CHECK(host.Push(MakeTick(1)));
    CHECK(host.Push(MakeTick(2)));

    // Valid baseline ack.
    Link::Ack good_ack{Link::kMagic, Link::kVersion, Link::kKindAck, 2, 3, 0x99887766u, 1, 1, 0, 0, 0};
    CHECK(!host.OnAck(10, nullptr, sizeof(good_ack), 3, 100));
    CHECK(!host.OnAck(10, &good_ack, 0, 3, 100));
    CHECK(!host.OnAck(10, &good_ack, sizeof(good_ack) - 1, 3, 100));
    CHECK(!host.OnAck(10, &good_ack, sizeof(good_ack) + 1, 3, 100));

    auto bad = good_ack;
    bad.magic ^= 1;
    CHECK(!host.OnAck(10, &bad, sizeof(bad), 3, 100));
    bad = good_ack;
    bad.version = Link::kVersion + 1;
    CHECK(!host.OnAck(10, &bad, sizeof(bad), 3, 100));
    bad = good_ack;
    bad.kind = Link::kKindTicks;
    CHECK(!host.OnAck(10, &bad, sizeof(bad), 3, 100));
    bad = good_ack;
    bad.count = 4;
    CHECK(!host.OnAck(10, &bad, sizeof(bad), 3, 100));
    bad = good_ack;
    bad.client = 0;
    CHECK(!host.OnAck(10, &bad, sizeof(bad), 3, 100));
    bad = good_ack;
    bad.client = Link::kMaxClients;
    CHECK(!host.OnAck(10, &bad, sizeof(bad), Link::kMaxClients + 1, 100));
    CHECK(!host.peer(2).connected);

    // Client 1 is now accepted.
    {
        Link::Host c1_host;
        auto c1_ack = good_ack;
        c1_ack.client = 1;
        CHECK(c1_host.OnAck(11, &c1_ack, sizeof(c1_ack), 3, 100));
        CHECK(c1_host.peer(1).connected);
    }

    // A confirmation of ticks that were never sent must not stall the peer: the host still sends from tick 1.
    CHECK(host.OnAck(10, &good_ack, sizeof(good_ack), 3, 200));
    bad = good_ack;
    bad.next = INT32_MAX;
    host.OnAck(10, &bad, sizeof(bad), 3, 201);
    int first_sent = 0;
    host.Service(202, true, false, [&](uint64_t, const void* data, int) {
        Link::Header h{};
        std::memcpy(&h, data, sizeof(h));
        first_sent = h.first;
        CHECK(h.ticks == 2);
    });
    CHECK(first_sent == 1);

    // Malformed tick packets.
    Link::Header good_hdr{Link::kMagic, Link::kVersion, Link::kKindTicks, 0, 1, 0x99887766u, 1};
    CHECK(!client.OnTicks(nullptr, sizeof(good_hdr), 100));
    CHECK(!client.OnTicks(&good_hdr, 0, 100));
    CHECK(!client.OnTicks(&good_hdr, sizeof(good_hdr) - 1, 100));

    auto bad_hdr = good_hdr;
    bad_hdr.magic ^= 1;
    CHECK(!client.OnTicks(&bad_hdr, sizeof(bad_hdr), 100));
    bad_hdr = good_hdr;
    bad_hdr.version = Link::kVersion + 1;
    CHECK(!client.OnTicks(&bad_hdr, sizeof(bad_hdr), 100));
    bad_hdr = good_hdr;
    bad_hdr.kind = Link::kKindAck;
    CHECK(!client.OnTicks(&bad_hdr, sizeof(bad_hdr), 100));
    bad_hdr = good_hdr;
    bad_hdr.nonce ^= 1;
    CHECK(!client.OnTicks(&bad_hdr, sizeof(bad_hdr), 100));

    // Tick count above limit.
    std::vector<uint8_t> oversized(sizeof(Link::Header) +
                                   (Link::kTicksPerPacket + 1) * sizeof(Link::Tick));
    bad_hdr = good_hdr;
    bad_hdr.ticks = Link::kTicksPerPacket + 1;
    std::memcpy(oversized.data(), &bad_hdr, sizeof(bad_hdr));
    CHECK(!client.OnTicks(oversized.data(), oversized.size(), 100));

    // Truncated tick payload.
    {
        const Link::Tick t1 = MakeTick(1);
        std::vector<uint8_t> valid(sizeof(Link::Header) + Link::kMaxEncodedTick);
        size_t enc = Link::EncodeTick(t1, nullptr, valid.data() + sizeof(Link::Header),
                                      Link::kMaxEncodedTick);
        CHECK(enc > 1);
        bad_hdr = good_hdr;
        bad_hdr.ticks = 1;
        bad_hdr.first = 1;
        std::memcpy(valid.data(), &bad_hdr, sizeof(bad_hdr));
        CHECK(!client.OnTicks(valid.data(), sizeof(Link::Header) + enc - 1, 100));

        // Extra trailing byte after a valid encoded tick.
        valid[sizeof(Link::Header) + enc] = 0;
        CHECK(!client.OnTicks(valid.data(), sizeof(Link::Header) + enc + 1, 100));

        // Packet larger than kMaxPacket.
        std::vector<uint8_t> too_big(Link::kMaxPacket + 1, 0);
        std::memcpy(too_big.data(), &bad_hdr, sizeof(bad_hdr));
        CHECK(!client.OnTicks(too_big.data(), too_big.size(), 100));

        // Unused trailing bitmap bit set (bit >= kGroups).
        std::vector<uint8_t> bad_bits(sizeof(Link::Header) + enc);
        std::memcpy(bad_bits.data(), valid.data(), bad_bits.size());
        bad_bits[sizeof(Link::Header) + Link::kGroupBytes - 1] |= 0x80;
        CHECK(!client.OnTicks(bad_bits.data(), bad_bits.size(), 100));

        // Nonzero group bit with mask byte 0.
        uint8_t zero_mask[sizeof(Link::Header) + Link::kGroupBytes + 1]{};
        std::memcpy(zero_mask, &bad_hdr, sizeof(bad_hdr));
        zero_mask[sizeof(Link::Header)] = 1; // group 0 present, mask byte 0 follows
        CHECK(!client.OnTicks(zero_mask, sizeof(zero_mask), 100));

        // An index range past the end of int.
        bad_hdr.first = INT32_MAX;
        std::memcpy(valid.data(), &bad_hdr, sizeof(bad_hdr));
        CHECK(!client.OnTicks(valid.data(), sizeof(Link::Header) + enc, 100));
    }

    CHECK(!client.started());
    CHECK(client.next() == 1);
    CHECK(client.waiting() == 0);
    CHECK(client.heard() == 0);

    // Index jump resets stream and returns false.
    CHECK(!host.Push(MakeTick(10)));
    CHECK(host.end() == 11);
    CHECK(host.Push(MakeTick(11)));
    CHECK(host.end() == 12);
}

static void TestLossyDualClientInput() {
    constexpr uint64_t kClient1Id = 0x4001;
    constexpr uint64_t kClient2Id = 0x4002;
    constexpr int kCount = 3;
    constexpr int kTotalTicks = 600;
    constexpr uint64_t kStepMs = 16;
    constexpr uint64_t kStopChangingAt = 16000;

    Link::Host host;
    Link::Client c1;
    Link::Client c2;
    c1.Reset(0x10101010u, 1);
    c2.Reset(0x20202020u, 1);

    FakeNetwork net1(55551u);
    net1.drop_prob = 0.30;
    net1.dup_prob = 0.15;
    net1.min_delay = 10;
    net1.max_delay = 90;

    FakeNetwork net2(55552u);
    net2.drop_prob = 0.30;
    net2.dup_prob = 0.15;
    net2.min_delay = 10;
    net2.max_delay = 90;

    int pushed = 0;
    int got1 = 0;
    int got2 = 0;
    uint32_t seq1 = 0;
    uint32_t seq2 = 0;
    uint32_t seen1 = 0;
    uint32_t seen2 = 0;
    uint8_t final1[Link::kActionSize]{};
    uint8_t final2[Link::kActionSize]{};
    uint64_t next_tick_ms = 0;

    for (uint64_t now = 0; now <= 30000; now += kStepMs) {
        while (pushed < kTotalTicks && now >= next_tick_ms) {
            ++pushed;
            CHECK(host.Push(MakeTick(pushed)));
            next_tick_ms += (pushed % 3 == 0) ? 34 : 33;
        }

        if (now <= kStopChangingAt) {
            if (now % 32 == 0) {
                ++seq1;
                FillAction(final1, 1, seq1);
                c1.SetAction(1, final1);
            }
            if (now % 48 == 0) {
                ++seq2;
                FillAction(final2, 2, seq2);
                c2.SetAction(2, final2);
            }
        }

        auto on_host = [&](uint64_t from, const void* data, size_t size) {
            host.OnAck(from, data, size, kCount, now);
        };
        net1.Deliver(now, on_host, [&](const void* data, size_t size) {
            c1.OnTicks(data, size, now);
        });
        net2.Deliver(now, on_host, [&](const void* data, size_t size) {
            c2.OnTicks(data, size, now);
        });

        c1.Service(now, 1, kCount, true, [&](const void* data, int size) {
            net1.Send(now, kClient1Id, true, data, size);
        });
        c2.Service(now, 2, kCount, true, [&](const void* data, int size) {
            net2.Send(now, kClient2Id, true, data, size);
        });
        host.Service(now, true, false, [&](uint64_t target, const void* data, int size) {
            if (target == kClient1Id)
                net1.Send(now, 1, false, data, size);
            else if (target == kClient2Id)
                net2.Send(now, 1, false, data, size);
        });

        const uint8_t* a1 = host.Action(1, now);
        if (a1) {
            CHECK(a1[0] == 1);
            uint32_t s = 0;
            std::memcpy(&s, a1 + 1, sizeof(s));
            CHECK(s >= seen1);
            seen1 = s;
        }
        const uint8_t* a2 = host.Action(2, now);
        if (a2) {
            CHECK(a2[0] == 2);
            uint32_t s = 0;
            std::memcpy(&s, a2 + 1, sizeof(s));
            CHECK(s >= seen2);
            seen2 = s;
        }

        Link::Tick t{};
        while (c1.Pop(t)) {
            ++got1;
            Link::Tick expected = MakeTick(got1);
            CHECK(std::memcmp(&t, &expected, sizeof(Link::Tick)) == 0);
        }
        while (c2.Pop(t)) {
            ++got2;
            Link::Tick expected = MakeTick(got2);
            CHECK(std::memcmp(&t, &expected, sizeof(Link::Tick)) == 0);
        }

        if (got1 == kTotalTicks && got2 == kTotalTicks && now >= kStopChangingAt + 1000)
            break;
    }

    CHECK(pushed == kTotalTicks);
    CHECK(got1 == kTotalTicks);
    CHECK(got2 == kTotalTicks);
    CHECK(seq1 > 0 && seq2 > 0);

    const uint8_t* end1 = host.Action(1, 30000);
    const uint8_t* end2 = host.Action(2, 30000);
    CHECK(end1 != nullptr && std::memcmp(end1, final1, Link::kActionSize) == 0);
    CHECK(end2 != nullptr && std::memcmp(end2, final2, Link::kActionSize) == 0);
}

static void TestSeqOrderingAndWrap() {
    Link::Host host;
    Link::Input in{};
    in.player = 2;

    FillAction(in.action, 2, 10);
    auto pkt = BuildAck(2, 3, 0xABCDEF01u, 1, 0xFFFFFFFEu, {in});
    CHECK(host.OnAck(20, pkt.data(), pkt.size(), 3, 100));
    CHECK(host.Action(2, 100) != nullptr);
    CHECK(std::memcmp(host.Action(2, 100), in.action, Link::kActionSize) == 0);

    // Older seq must not bring back an old action.
    Link::Input old_in{};
    old_in.player = 2;
    FillAction(old_in.action, 2, 9);
    auto old_pkt = BuildAck(2, 3, 0xABCDEF01u, 1, 0xFFFFFFFDu, {old_in});
    CHECK(host.OnAck(20, old_pkt.data(), old_pkt.size(), 3, 110));
    CHECK(std::memcmp(host.Action(2, 110), in.action, Link::kActionSize) == 0);

    // Same seq is also ignored.
    auto same_pkt = BuildAck(2, 3, 0xABCDEF01u, 1, 0xFFFFFFFEu, {old_in});
    CHECK(host.OnAck(20, same_pkt.data(), same_pkt.size(), 3, 120));
    CHECK(std::memcmp(host.Action(2, 120), in.action, Link::kActionSize) == 0);

    // Wrap across UINT32_MAX: seq 1 is newer than 0xFFFFFFFE.
    Link::Input wrap_in{};
    wrap_in.player = 2;
    FillAction(wrap_in.action, 2, 11);
    auto wrap_pkt = BuildAck(2, 3, 0xABCDEF01u, 1, 1u, {wrap_in});
    CHECK(host.OnAck(20, wrap_pkt.data(), wrap_pkt.size(), 3, 130));
    CHECK(std::memcmp(host.Action(2, 130), wrap_in.action, Link::kActionSize) == 0);

    // Pre-wrap seq 0xFFFFFFFF is older than 1 and must be ignored.
    auto pre_wrap_pkt = BuildAck(2, 3, 0xABCDEF01u, 1, 0xFFFFFFFFu, {old_in});
    CHECK(host.OnAck(20, pre_wrap_pkt.data(), pre_wrap_pkt.size(), 3, 140));
    CHECK(std::memcmp(host.Action(2, 140), wrap_in.action, Link::kActionSize) == 0);
}

static void TestInputValidationAndEmptyList() {
    Link::Host host;
    Link::Input base{};
    base.player = 1;
    FillAction(base.action, 1, 1);

    auto seed_pkt = BuildAck(1, 3, 0x11111111u, 1, 5, {base});
    CHECK(host.OnAck(10, seed_pkt.data(), seed_pkt.size(), 3, 100));
    CHECK(host.Action(1, 100) != nullptr);

    // Entry for player 0: rejected without changing state.
    Link::Input bad0{};
    bad0.player = 0;
    FillAction(bad0.action, 0, 2);
    auto p0 = BuildAck(1, 3, 0x11111111u, 1, 6, {bad0});
    CHECK(!host.OnAck(10, p0.data(), p0.size(), 3, 200));
    CHECK(std::memcmp(host.Action(1, 200), base.action, Link::kActionSize) == 0);
    CHECK(host.peer(1).seq == 5);

    // Entry for player == count: rejected without changing state.
    Link::Input bad_count{};
    bad_count.player = 3;
    FillAction(bad_count.action, 3, 3);
    auto pc = BuildAck(1, 3, 0x11111111u, 1, 7, {base, bad_count});
    CHECK(!host.OnAck(10, pc.data(), pc.size(), 3, 210));
    CHECK(host.peer(1).seq == 5);

    // inputs > kMaxPlayers: rejected without changing state.
    Link::Ack too_many{Link::kMagic, Link::kVersion, Link::kKindAck, 1, 3, 0x11111111u, 1, 8, Link::kMaxPlayers + 1, 0, 0};
    std::vector<uint8_t> pm(sizeof(Link::Ack) + (Link::kMaxPlayers + 1) * sizeof(Link::Input));
    std::memcpy(pm.data(), &too_many, sizeof(too_many));
    CHECK(!host.OnAck(10, pm.data(), pm.size(), 3, 220));
    CHECK(host.peer(1).seq == 5);

    // Size not matching inputs: rejected without changing state.
    auto mismatched = seed_pkt;
    mismatched.pop_back();
    CHECK(!host.OnAck(10, mismatched.data(), mismatched.size(), 3, 230));
    mismatched = seed_pkt;
    mismatched.push_back(0);
    CHECK(!host.OnAck(10, mismatched.data(), mismatched.size(), 3, 230));
    CHECK(host.peer(1).seq == 5);

    // inputs = 0 is accepted and leaves Action null.
    auto empty_pkt = BuildAck(1, 3, 0x11111111u, 1, 6, {});
    CHECK(host.OnAck(10, empty_pkt.data(), empty_pkt.size(), 3, 240));
    CHECK(host.Action(1, 240) == nullptr);

    // Allowed mask rejects player numbers outside the mask without changing state.
    Link::Input p1{};
    p1.player = 1;
    FillAction(p1.action, 1, 10);
    Link::Input p2{};
    p2.player = 2;
    FillAction(p2.action, 2, 10);
    auto allowed_ok = BuildAck(1, 4, 0x22222222u, 1, 1, {p1});
    CHECK(host.OnAck(10, allowed_ok.data(), allowed_ok.size(), 4, 250, (1u << 1) | (1u << 3)));
    CHECK(host.Action(1, 250) != nullptr);
    auto disallowed = BuildAck(1, 4, 0x22222222u, 1, 2, {p1, p2});
    CHECK(!host.OnAck(10, disallowed.data(), disallowed.size(), 4, 260, (1u << 1) | (1u << 3)));
    CHECK(host.peer(1).seq == 1);
    CHECK(host.Action(2, 260) == nullptr);
}

static void TestNonceDropAndResetClearActions() {
    Link::Host host;
    Link::Input p1{};
    p1.player = 1;
    FillAction(p1.action, 1, 1);
    Link::Input p2{};
    p2.player = 2;
    FillAction(p2.action, 2, 1);

    auto both = BuildAck(1, 3, 0xAAAABBBBu, 1, 1, {p1, p2});
    CHECK(host.OnAck(10, both.data(), both.size(), 3, 100));
    CHECK(host.Action(1, 100) != nullptr);
    CHECK(host.Action(2, 100) != nullptr);

    // A packet whose list no longer names player 2 drops player 2's action.
    auto only1 = BuildAck(1, 3, 0xAAAABBBBu, 1, 2, {p1});
    CHECK(host.OnAck(10, only1.data(), only1.size(), 3, 110));
    CHECK(host.Action(1, 110) != nullptr);
    CHECK(host.Action(2, 110) == nullptr);

    // A new nonce clears the old action.
    auto new_nonce = BuildAck(1, 3, 0xCCCCDDDDu, 1, 1, {});
    CHECK(host.OnAck(10, new_nonce.data(), new_nonce.size(), 3, 120));
    CHECK(host.Action(1, 120) == nullptr);

    // Re-populate and verify Host::Reset clears all actions.
    auto repop = BuildAck(1, 3, 0xCCCCDDDDu, 1, 2, {p1, p2});
    CHECK(host.OnAck(10, repop.data(), repop.size(), 3, 130));
    CHECK(host.Action(1, 130) != nullptr);
    CHECK(host.Action(2, 130) != nullptr);
    host.Reset();
    CHECK(host.Action(1, 130) == nullptr);
    CHECK(host.Action(2, 130) == nullptr);
}

static void TestActionTimeoutAndRecovery() {
    Link::Host host;
    Link::Input p1{};
    p1.player = 1;
    FillAction(p1.action, 1, 42);

    auto pkt1 = BuildAck(1, 3, 0x12345678u, 1, 1, {p1});
    CHECK(host.OnAck(10, pkt1.data(), pkt1.size(), 3, 1000));
    CHECK(host.Action(1, 1000 + Link::kPeerTimeoutMs) != nullptr);
    CHECK(host.Action(1, 1000 + Link::kPeerTimeoutMs + 1) == nullptr);

    // Comes back with the client's next packet.
    auto pkt2 = BuildAck(1, 3, 0x12345678u, 1, 2, {p1});
    CHECK(host.OnAck(10, pkt2.data(), pkt2.size(), 3, 1000 + Link::kPeerTimeoutMs + 50));
    const uint8_t* restored = host.Action(1, 1000 + Link::kPeerTimeoutMs + 50);
    CHECK(restored != nullptr);
    CHECK(std::memcmp(restored, p1.action, Link::kActionSize) == 0);
}

static void TestClientSendingRate() {
    Link::Client client;
    client.Reset(0x77777777u, 1);

    uint8_t act[Link::kActionSize]{};
    FillAction(act, 1, 1);
    client.SetAction(1, act);

    // Out-of-range players are ignored.
    uint8_t ignored[Link::kActionSize]{};
    FillAction(ignored, 0, 99);
    client.SetAction(0, ignored);
    client.SetAction(Link::kMaxPlayers, ignored);

    int sent_count = 0;
    uint32_t last_seq = 0;
    auto send = [&](const void* data, int size) {
        CHECK(size >= static_cast<int>(sizeof(Link::Ack)));
        Link::Ack ack{};
        std::memcpy(&ack, data, sizeof(ack));
        CHECK(ack.seq == last_seq + 1);
        last_seq = ack.seq;
        CHECK(ack.inputs == 1);
        ++sent_count;
    };

    // First call sends at once.
    client.Service(0, 1, 3, false, send);
    CHECK(sent_count == 1);

    // With unchanged action and no ticks, only the kAckMs interval sends.
    for (uint64_t now = 16; now < Link::kAckMs; now += 16) {
        client.SetAction(1, act); // identical bytes do not mark changed
        client.Service(now, 1, 3, false, send);
    }
    CHECK(sent_count == 1);
    client.Service(Link::kAckMs, 1, 3, false, send);
    CHECK(sent_count == 2);

    // Changed action sends at once on the next clock step.
    FillAction(act, 1, 2);
    client.SetAction(1, act);
    client.Service(Link::kAckMs + 16, 1, 3, false, send);
    CHECK(sent_count == 3);

    // Several changes within the same `now` cost at most one packet.
    FillAction(act, 1, 3);
    client.SetAction(1, act);
    client.Service(Link::kAckMs + 16, 1, 3, false, send);
    FillAction(act, 1, 4);
    client.SetAction(1, act);
    client.Service(Link::kAckMs + 16, 1, 3, false, send);
    CHECK(sent_count == 3);

    // Sent on the next clock step with the latest bytes.
    uint8_t sent_action[Link::kActionSize]{};
    client.Service(Link::kAckMs + 32, 1, 3, false, [&](const void* data, int size) {
        CHECK(size == static_cast<int>(sizeof(Link::Ack) + sizeof(Link::Input)));
        Link::Input in{};
        std::memcpy(&in, static_cast<const uint8_t*>(data) + sizeof(Link::Ack), sizeof(in));
        std::memcpy(sent_action, in.action, Link::kActionSize);
        send(data, size);
    });
    CHECK(sent_count == 4);
    CHECK(std::memcmp(sent_action, act, Link::kActionSize) == 0);

    // Changing ready sends at once, limited to one per clock step.
    client.Service(Link::kAckMs + 32, 1, 3, true, send);
    CHECK(sent_count == 4);
    uint8_t ready_flags = 0;
    client.Service(Link::kAckMs + 48, 1, 3, true, [&](const void* data, int size) {
        Link::Ack ack{};
        std::memcpy(&ack, data, sizeof(ack));
        ready_flags = ack.flags;
        send(data, size);
    });
    CHECK(sent_count == 5);
    CHECK((ready_flags & Link::kAckReady) != 0);

    // Reset clears actions and seq.
    client.Reset(0x88888888u, 1);
    client.Service(200, 1, 3, false, [&](const void* data, int size) {
        CHECK(size == static_cast<int>(sizeof(Link::Ack)));
        Link::Ack ack{};
        std::memcpy(&ack, data, sizeof(ack));
        CHECK(ack.seq == 1);
        CHECK(ack.inputs == 0);
        CHECK((ack.flags & Link::kAckReady) == 0);
    });
}

static void TestReadyAndBacklog() {
    constexpr uint64_t kClient1Id = 0x5001;
    constexpr uint64_t kClient2Id = 0x5002;
    constexpr int kCount = 3;

    Link::Host host;
    Link::Client client;
    client.Reset(0x11221122u, 1);

    for (int i = 1; i <= 4; ++i)
        CHECK(host.Push(MakeTick(i)));

    // Client starts unready and receives ticks without popping them.
    client.Service(0, 1, kCount, false, [&](const void* data, int size) {
        CHECK(host.OnAck(kClient1Id, data, size, kCount, 0));
    });
    CHECK(!host.peer(1).ready);
    CHECK(host.peer(1).backlog == 0);

    host.Service(0, true, false, [&](uint64_t, const void* data, int size) {
        CHECK(client.OnTicks(data, static_cast<size_t>(size), 0));
    });
    CHECK(client.waiting() == 4);

    // Transition to ready sends backlog = 4 immediately on the next clock step.
    client.Service(16, 1, kCount, true, [&](const void* data, int size) {
        CHECK(host.OnAck(kClient1Id, data, size, kCount, 16));
    });
    CHECK(host.peer(1).ready);
    CHECK(host.peer(1).backlog == 4);

    // Overtaken ack with older seq must not restore old ready/backlog.
    auto older = BuildAck(1, kCount, 0x11221122u, 5, 1, {}, 0, 0);
    CHECK(host.OnAck(kClient1Id, older.data(), older.size(), kCount, 20));
    CHECK(host.peer(1).ready);
    CHECK(host.peer(1).backlog == 4);

    // Newer ack with loss and reordering updates ready and backlog to the latest values.
    auto s10 = BuildAck(2, kCount, 0x33443344u, 1, 10, {}, 0, 2);
    auto s12 = BuildAck(2, kCount, 0x33443344u, 1, 12, {}, Link::kAckReady, 7);
    auto s11 = BuildAck(2, kCount, 0x33443344u, 1, 11, {}, 0, 99);
    CHECK(host.OnAck(kClient2Id, s10.data(), s10.size(), kCount, 100));
    CHECK(!host.peer(2).ready && host.peer(2).backlog == 2);
    CHECK(host.OnAck(kClient2Id, s12.data(), s12.size(), kCount, 110));
    CHECK(host.peer(2).ready && host.peer(2).backlog == 7);
    CHECK(host.OnAck(kClient2Id, s11.data(), s11.size(), kCount, 120));
    CHECK(host.peer(2).ready && host.peer(2).backlog == 7);

    // Same check over a lossy, jittery network.
    Link::Host net_host;
    Link::Client net_client;
    net_client.Reset(0x44556677u, 1);
    for (int i = 1; i <= 10; ++i)
        CHECK(net_host.Push(MakeTick(i)));

    FakeNetwork net(77777u);
    net.drop_prob = 0.30;
    net.dup_prob = 0.15;
    net.min_delay = 10;
    net.max_delay = 90;

    for (uint64_t now = 0; now < 5000; now += 16) {
        net.Deliver(
            now,
            [&](uint64_t from, const void* data, size_t size) {
                net_host.OnAck(from, data, size, kCount, now);
            },
            [&](const void* data, size_t size) {
                net_client.OnTicks(data, size, now);
            });
        bool ready = (now >= 500);
        net_client.Service(now, 1, kCount, ready, [&](const void* data, int size) {
            net.Send(now, kClient1Id, true, data, size);
        });
        net_host.Service(now, true, false, [&](uint64_t, const void* data, int size) {
            net.Send(now, 1, false, data, size);
        });
        if (now >= 1500) {
            Link::Tick t{};
            while (net_client.Pop(t)) {}
        }
    }
    CHECK(net_host.peer(1).ready);
    CHECK(net_host.peer(1).backlog == 0);
}

static void TestReadyCountTimeoutAndReconnect() {
    Link::Host host;
    constexpr int kCount = 3;

    auto p1_ready = BuildAck(1, kCount, 0x1001u, 1, 1, {}, Link::kAckReady, 0);
    auto p2_unready = BuildAck(2, kCount, 0x2001u, 1, 1, {}, 0, 0);
    auto p2_ready = BuildAck(2, kCount, 0x2001u, 1, 2, {}, Link::kAckReady, 0);

    CHECK(host.ReadyCount(0) == 0);
    CHECK(host.OnAck(10, p1_ready.data(), p1_ready.size(), kCount, 100));
    CHECK(host.OnAck(20, p2_unready.data(), p2_unready.size(), kCount, 100));
    CHECK(host.ReadyCount(100) == 1);

    CHECK(host.OnAck(20, p2_ready.data(), p2_ready.size(), kCount, 200));
    CHECK(host.ReadyCount(200) == 2);

    // Peer 1 times out after kPeerTimeoutMs.
    CHECK(host.ReadyCount(100 + Link::kPeerTimeoutMs) == 2);
    CHECK(host.ReadyCount(100 + Link::kPeerTimeoutMs + 1) == 1);

    // Peer 1 reconnects with a new nonce: unready on its first ack.
    auto p1_reconnect_unready = BuildAck(1, kCount, 0x1002u, 1, 1, {}, 0, 3);
    CHECK(host.OnAck(10, p1_reconnect_unready.data(), p1_reconnect_unready.size(), kCount, 10200));
    CHECK(!host.peer(1).ready);
    CHECK(host.peer(1).backlog == 3);
    CHECK(!host.peer(1).follows);
    CHECK(!host.peer(1).waiting);
    CHECK(host.ReadyCount(10200) == 1); // peer 2 heard at 200 is still within kPeerTimeoutMs

    // Peer 2 times out at 10201.
    CHECK(host.ReadyCount(10201) == 0);

    // Peer 2 reconnects with a new nonce: ready on its first ack.
    auto p2_reconnect_ready = BuildAck(2, kCount, 0x2002u, 1, 1, {}, Link::kAckReady, 0);
    CHECK(host.OnAck(20, p2_reconnect_ready.data(), p2_reconnect_ready.size(), kCount, 10201));
    CHECK(host.peer(2).ready);
    CHECK(host.ReadyCount(10201) == 1);
}

static void TestNoWaitForRepair() {
    Link::Host host;
    constexpr uint8_t kCount = 3;
    int pushed = 0;
    auto push_to = [&](int target) {
        while (pushed < target)
            CHECK(host.Push(MakeTick(++pushed)));
    };
    uint32_t seq = 0;
    auto send_ack = [&](uint8_t client, int next, uint64_t now) {
        Link::Input in{};
        in.player = client;
        in.action[0] = 1;
        auto pkt = BuildAck(client, kCount, 0xAAA0u + client, next, ++seq, {in}, Link::kAckReady, 0);
        CHECK(host.OnAck(0x6000u + client, pkt.data(), pkt.size(), kCount, now));
    };

    push_to(100);
    send_ack(1, 101, 0);
    send_ack(2, 101, 0);
    CHECK(!host.ShouldWait(0));

    // Client 2 stands still. Without a repair the host waits for it, with one it plays on with client 1.
    push_to(200);
    send_ack(1, 201, 100);
    send_ack(2, 101, 100);
    CHECK(host.ShouldWait(100));
    host.SetRepairing(1u << 2);
    CHECK(!host.ShouldWait(100));
    CHECK(host.Quiet(2, 100));
    CHECK(!host.Quiet(1, 100));

    // Client 1 falls behind meanwhile: that still counts.
    push_to(300);
    CHECK(host.ShouldWait(200));
    send_ack(1, 301, 300);
    CHECK(!host.ShouldWait(300));

    // Repaired, but still far behind: it catches up first, then it counts again.
    host.SetRepairing(0);
    send_ack(2, 201, 400);
    CHECK(!host.ShouldWait(400));
    CHECK(!host.Quiet(2, 400));
    send_ack(2, 301, 500);
    CHECK(!host.ShouldWait(500));
    push_to(400);
    send_ack(1, 401, 600);
    send_ack(2, 301, 600);
    CHECK(host.ShouldWait(600));

    // Everybody is being repaired: nobody to play with, so the host waits.
    send_ack(1, 401, 700);
    send_ack(2, 401, 700);
    CHECK(!host.ShouldWait(700));
    push_to(500);
    host.SetRepairing((1u << 1) | (1u << 2));
    CHECK(host.ShouldWait(800));
    // Client 1 is back in the game: enough to play on.
    send_ack(1, 501, 900);
    host.SetRepairing(1u << 2);
    CHECK(!host.ShouldWait(900));
}

static void TestShouldWait() {
    Link::Host host;
    constexpr uint8_t kCount = 3;
    constexpr uint64_t kPeerId = 0x6002;
    int pushed = 0;
    auto push_to = [&](int target) {
        while (pushed < target) {
            ++pushed;
            CHECK(host.Push(MakeTick(pushed)));
        }
    };
    auto send_ack = [&](uint32_t seq, int next, uint8_t flags, uint16_t backlog, uint64_t now) {
        auto pkt = BuildAck(2, kCount, 0xAAA1u, next, seq, {}, flags, backlog);
        CHECK(host.OnAck(kPeerId, pkt.data(), pkt.size(), kCount, now));
    };

    push_to(100);
    // Loading peer never pauses the host even when far behind.
    send_ack(1, 1, 0, 0, 0);
    CHECK(!host.ShouldWait(0));
    CHECK(!host.peer(2).follows);

    // Ready peer that is still >= kCaughtUp behind never pauses the host.
    send_ack(2, 1, Link::kAckReady, 0, 100);
    CHECK(!host.ShouldWait(100));
    CHECK(!host.peer(2).follows);

    // Peer catches up (behind < kCaughtUp): begins following.
    send_ack(3, 80, Link::kAckReady, 0, 200);
    CHECK(!host.ShouldWait(200));
    CHECK(host.peer(2).follows);

    // Falls behind >= kMaxBehind: host waits.
    push_to(144); // end = 145, behind = 145 - 80 = 65
    CHECK(host.ShouldWait(300));
    CHECK(host.peer(2).waiting);

    // Backlog counts as behind too: next = 100, backlog = 20 -> pos = 80, behind = 65.
    send_ack(4, 100, Link::kAckReady, 20, 400);
    CHECK(host.ShouldWait(400));

    // Resumes when behind < kMaxBehind.
    send_ack(5, 100, Link::kAckReady, 18, 500); // pos = 82, behind = 63
    CHECK(!host.ShouldWait(500));
    CHECK(!host.peer(2).waiting);

    // Slow peer that keeps moving makes the host keep waiting beyond kMaxWaitMs.
    push_to(200); // end = 201
    send_ack(6, 100, Link::kAckReady, 0, 1000);
    CHECK(host.ShouldWait(1000));
    for (uint64_t t = 2000; t <= 16000; t += 2000) {
        int next = 100 + static_cast<int>(t / 2000);
        push_to(200 + static_cast<int>(t / 2000));
        send_ack(6 + static_cast<uint32_t>(t / 2000), next, Link::kAckReady, 0, t);
        CHECK(host.ShouldWait(t));
    }

    // Stalled peer (even if next and backlog grow together so pos = next - backlog stays flat)
    // is given up after kMaxWaitMs.
    uint64_t stall_start = 20000;
    int stall_next = 110;
    uint16_t stall_backlog = 0;
    send_ack(100, stall_next, Link::kAckReady, stall_backlog, stall_start);
    CHECK(host.ShouldWait(stall_start));
    // Halfway through: network receives more ticks, backlog grows by the same amount.
    send_ack(101, stall_next + 10, Link::kAckReady, stall_backlog + 10, stall_start + 5000);
    CHECK(host.ShouldWait(stall_start + 5000));
    // At kMaxWaitMs - 1: still waiting.
    CHECK(host.ShouldWait(stall_start + Link::kMaxWaitMs - 1));
    // At kMaxWaitMs: gives up and stops following.
    CHECK(!host.ShouldWait(stall_start + Link::kMaxWaitMs));
    CHECK(!host.peer(2).follows);
    CHECK(!host.peer(2).waiting);

    // Still far behind: does not follow again yet.
    send_ack(102, stall_next + 15, Link::kAckReady, stall_backlog + 10, stall_start + Link::kMaxWaitMs + 100);
    CHECK(!host.ShouldWait(stall_start + Link::kMaxWaitMs + 100));
    CHECK(!host.peer(2).follows);

    // Catches up (behind < kCaughtUp): follows again.
    int cur_end = host.end();
    send_ack(103, cur_end - 10, Link::kAckReady, 0, stall_start + Link::kMaxWaitMs + 200);
    CHECK(!host.ShouldWait(stall_start + Link::kMaxWaitMs + 200));
    CHECK(host.peer(2).follows);

    // A second stall gets its full kMaxWaitMs while the peer keeps talking.
    uint64_t stall2_start = 40000;
    push_to(cur_end + 80);
    send_ack(104, cur_end - 10, Link::kAckReady, 0, stall2_start);
    CHECK(host.ShouldWait(stall2_start));
    send_ack(105, cur_end - 10, Link::kAckReady, 0, stall2_start + Link::kWaitSilentMs);
    CHECK(host.ShouldWait(stall2_start + Link::kMaxWaitMs - 1));
    CHECK(!host.ShouldWait(stall2_start + Link::kMaxWaitMs));
    CHECK(!host.peer(2).follows);
    CHECK(!host.peer(2).waiting);

    // A peer that is not ready clears follows/waiting even while another peer is checked.
    send_ack(106, host.end(), Link::kAckReady, 0, 60000);
    CHECK(!host.ShouldWait(60000));
    CHECK(host.peer(2).follows);
    send_ack(107, host.end(), 0, 0, 60100);
    CHECK(!host.ShouldWait(60100));
    CHECK(!host.peer(2).follows);
    CHECK(!host.peer(2).waiting);
}

static void TestLeaving() {
    constexpr uint64_t kClientId = 0x7002;
    constexpr int kCount = 3;

    // Packet carrying ticks while leaving also carries kTicksLeaving.
    {
        Link::Host host;
        Link::Client client;
        client.Reset(0x88776655u, 1);
        CHECK(host.Push(MakeTick(1)));
        client.Service(0, 2, kCount, true, [&](const void* data, int size) {
            CHECK(host.OnAck(kClientId, data, size, kCount, 0));
        });
        int tick_packets = 0;
        host.Service(0, true, true, [&](uint64_t, const void* data, int size) {
            Link::Header h{};
            std::memcpy(&h, data, sizeof(h));
            if (h.ticks > 0) {
                ++tick_packets;
                CHECK((h.flags & Link::kTicksLeaving) != 0);
            }
            CHECK(client.OnTicks(data, static_cast<size_t>(size), 0));
        });
        CHECK(tick_packets == 1);
        CHECK(client.leaving());

        // Subsequent packet without leaving flag does not clear leaving().
        host.Service(60, true, false, [&](uint64_t, const void* data, int size) {
            Link::Header h{};
            std::memcpy(&h, data, sizeof(h));
            CHECK((h.flags & Link::kTicksLeaving) == 0);
            CHECK(client.OnTicks(data, static_cast<size_t>(size), 60));
        });
        CHECK(client.leaving());

        // Reset clears leaving().
        client.Reset(0x88776656u, 1);
        CHECK(!client.leaving());
    }

    // With 30% packet loss, leaving arrives within 1 s via empty kLeaveMs packets.
    {
        Link::Host host;
        Link::Client client;
        client.Reset(0x99881122u, 1);
        client.Service(0, 2, kCount, true, [&](const void* data, int size) {
            CHECK(host.OnAck(kClientId, data, size, kCount, 0));
        });

        FakeNetwork net(99999u);
        net.drop_prob = 0.30;
        net.min_delay = 5;
        net.max_delay = 30;

        uint64_t arrived_at = 0;
        bool arrived = false;
        int empty_sent = 0;
        for (uint64_t now = 0; now <= 1000; now += 16) {
            net.Deliver(
                now,
                [&](uint64_t from, const void* data, size_t size) {
                    host.OnAck(from, data, size, kCount, now);
                },
                [&](const void* data, size_t size) {
                    client.OnTicks(data, size, now);
                });
            host.Service(now, true, true, [&](uint64_t, const void* data, int size) {
                Link::Header h{};
                std::memcpy(&h, data, sizeof(h));
                CHECK(h.ticks == 0);
                CHECK((h.flags & Link::kTicksLeaving) != 0);
                ++empty_sent;
                net.Send(now, 1, false, data, size);
            });
            if (!arrived && client.leaving()) {
                arrived = true;
                arrived_at = now;
            }
        }
        CHECK(arrived);
        CHECK(arrived_at <= 1000);
        // About 1000 / 50 = 20 empty packets sent in 1 s.
        CHECK(empty_sent >= 15);
    }
}

static void TestVersion3RefusedAndSizes() {
    static_assert(sizeof(Link::Tick) == 784, "Tick must be 784 bytes");
    static_assert(sizeof(Link::Input) == 52, "Input must stay 52 bytes");
    static_assert(sizeof(Link::Ack) == 24, "Ack must stay 24 bytes");
    static_assert(sizeof(Link::Header) == 16, "Header must stay 16 bytes");
    static_assert(Link::kVersion == 7, "kVersion must be 7");

    Link::Host host;
    Link::Ack v6_ack{Link::kMagic, 6, Link::kKindAck, 1, 3, 0x11223344u, 1, 1, 0, 0, 0};
    CHECK(!host.OnAck(10, &v6_ack, sizeof(v6_ack), 3, 100));
    CHECK(!host.peer(1).connected);

    Link::Client client;
    client.Reset(0x11223344u, 1);
    Link::Header v6_hdr{Link::kMagic, 6, Link::kKindTicks, 0, Link::kTicksStarted, 0x11223344u, 1};
    CHECK(!client.OnTicks(&v6_hdr, sizeof(v6_hdr), 100));
    CHECK(!client.started());
    CHECK(client.heard() == 0);
}

static void TestEightPlayersAndGoneBit7() {
    constexpr uint64_t kClientId = 0x9007;
    constexpr int kCount = 8;

    Link::Host host;
    Link::Client client;
    client.Reset(0x88880001u, 1);

    // Players 2-7 set in extra[0..5], plus gone bit 7.
    Link::Tick t = MakeTick(1);
    t.state = 0;
    t.mask = 0xFCu | (1u << (Link::kGoneShift + 7));
    for (int e = 0; e < 6; ++e) {
        for (int b = 0; b < Link::kActionSize; ++b)
            t.extra[e][b] = static_cast<uint8_t>((e * 37 + b * 11 + 3) & 0xFF);
    }
    CHECK(host.Push(t));

    // Default allowed mask (0xFE) accepts player 7 on client 7.
    Link::Input p7{};
    p7.player = 7;
    FillAction(p7.action, 7, 1);
    auto ack = BuildAck(7, kCount, 0x88880001u, 1, 1, {p7});
    CHECK(host.OnAck(kClientId, ack.data(), ack.size(), kCount, 0));
    CHECK(host.Action(7, 0) != nullptr);
    CHECK(std::memcmp(host.Action(7, 0), p7.action, Link::kActionSize) == 0);

    host.Service(0, true, false, [&](uint64_t, const void* data, int size) {
        CHECK(client.OnTicks(data, static_cast<size_t>(size), 0));
    });

    Link::Tick got{};
    CHECK(client.Pop(got));
    CHECK(got.mask == t.mask);
    CHECK(((got.mask >> Link::kGoneShift) & 0xFFu) == (1u << 7));
    CHECK(std::memcmp(&got, &t, sizeof(Link::Tick)) == 0);
}

static void TestAdvanceStallAndHealthyVsSilent() {
    Link::Host host;
    constexpr uint8_t kCount = 3;
    constexpr uint64_t kPeerId = 0x8001;

    // First Advance after Reset only stores the clock.
    host.Advance(1000);
    auto ack = BuildAck(1, kCount, 0x55550001u, 1, 1, {}, Link::kAckReady, 0);
    CHECK(host.OnAck(kPeerId, ack.data(), ack.size(), kCount, 1000));
    CHECK(host.Here(1, 1000));

    // A 12 s host stall shifts heard forward so the healthy peer stays Here.
    host.Advance(13000);
    CHECK(host.Here(1, 13000));
    CHECK(host.peer(1).heard == 13000 - Link::kStallMs);
    CHECK(host.peer(1).progress == 13000 - Link::kStallMs);

    // Without a stall (steps <= kStallMs), a silent peer is not revived.
    for (uint64_t t = 14000; t <= 22000; t += 1000)
        host.Advance(t);
    CHECK(host.Here(1, 22000));
    host.Advance(22001);
    CHECK(!host.Here(1, 22001));

    // A host that is slow all the time still gives up on a silent peer.
    host.Reset();
    CHECK(host.OnAck(kPeerId, ack.data(), ack.size(), kCount, 1000));
    uint64_t slow = 1000;
    for (int i = 0; i < 12; ++i)
        host.Advance(slow += 1100);
    CHECK(!host.Here(1, slow));

    // Reset clears the stored clock so the next Advance does not shift a newly connected peer.
    host.Reset();
    auto ack2 = BuildAck(1, kCount, 0x55550002u, 1, 1, {}, Link::kAckReady, 0);
    CHECK(host.OnAck(kPeerId, ack2.data(), ack2.size(), kCount, 50000));
    host.Advance(62000);
    CHECK(host.peer(1).heard == 50000);
}

static void TestHereAndSilent() {
    Link::Host host;
    constexpr uint8_t kCount = 3;

    // Never-connected client is not Here and does not make the host Silent.
    CHECK(!host.Here(1, 0));
    CHECK(!host.Here(-1, 0));
    CHECK(!host.Here(Link::kMaxClients, 0));
    CHECK(!host.Silent(0));

    auto ack = BuildAck(1, kCount, 0x66660001u, 1, 1, {});
    CHECK(host.OnAck(10, ack.data(), ack.size(), kCount, 1000));

    CHECK(!host.Silent(1000 + Link::kWaitSilentMs - 1));
    CHECK(host.Silent(1000 + Link::kWaitSilentMs));

    CHECK(host.Here(1, 1000 + Link::kPeerTimeoutMs));
    CHECK(!host.Here(1, 1000 + Link::kPeerTimeoutMs + 1));
}

static void TestQuietAndRest() {
    Link::Host host;
    constexpr uint8_t kCount = 3;

    // No slot -> Quiet is false.
    CHECK(!host.Quiet(1, 5000));
    CHECK(!host.Quiet(-1, 5000));
    CHECK(!host.Quiet(Link::kMaxPlayers, 5000));

    Link::Input p1{};
    p1.player = 1;
    FillAction(p1.action, 1, 7);
    auto ack = BuildAck(1, kCount, 0x77770001u, 1, 1, {p1});
    CHECK(host.OnAck(10, ack.data(), ack.size(), kCount, 1000));

    CHECK(!host.Quiet(1, 1000 + Link::kQuietMs));
    CHECK(host.Quiet(1, 1000 + Link::kQuietMs + 1));

    // Rest zeroes +0 (u32), +12/+16 (floats), +20 (float), +30 (u16) and keeps all other bytes.
    uint8_t buf[Link::kActionSize];
    for (size_t i = 0; i < sizeof(buf); ++i)
        buf[i] = static_cast<uint8_t>(0xA0 + i);
    uint8_t expected[Link::kActionSize];
    std::memcpy(expected, buf, sizeof(buf));
    std::memset(expected + 0, 0, 4);
    std::memset(expected + 12, 0, 8);
    std::memset(expected + 20, 0, 4);
    std::memset(expected + 30, 0, 2);

    Link::Rest(buf);
    CHECK(std::memcmp(buf, expected, sizeof(buf)) == 0);
}

static void TestShouldWaitStopsAtWaitSilentMs() {
    Link::Host host;
    constexpr uint8_t kCount = 3;
    constexpr uint64_t kPeerId = 0x8002;

    for (int i = 1; i <= 100; ++i)
        CHECK(host.Push(MakeTick(i)));

    auto ack = BuildAck(2, kCount, 0x88880001u, 80, 1, {}, Link::kAckReady, 0);
    CHECK(host.OnAck(kPeerId, ack.data(), ack.size(), kCount, 1000));
    CHECK(!host.ShouldWait(1000));
    CHECK(host.peer(2).follows);

    // Push past kMaxBehind so the host waits.
    for (int i = 101; i <= 150; ++i)
        CHECK(host.Push(MakeTick(i)));
    CHECK(host.ShouldWait(1000 + Link::kWaitSilentMs));
    CHECK(host.peer(2).waiting);

    // Silent for more than kWaitSilentMs: stop waiting and stop following.
    CHECK(!host.ShouldWait(1000 + Link::kWaitSilentMs + 1));
    CHECK(!host.peer(2).follows);
    CHECK(!host.peer(2).waiting);

    // Catches up later: follows again.
    auto caught = BuildAck(2, kCount, 0x88880001u, host.end() - 10, 2, {}, Link::kAckReady, 0);
    CHECK(host.OnAck(kPeerId, caught.data(), caught.size(), kCount, 20000));
    CHECK(!host.ShouldWait(20000));
    CHECK(host.peer(2).follows);
}

static void TestGoneMaskRoundTrip() {
    constexpr uint64_t kClientId = 0x9002;
    constexpr int kCount = 3;

    Link::Host host;
    Link::Client client;
    client.Reset(0x99990001u, 1);

    // Tick 1: gone bits only (no extra action bits).
    Link::Tick t1 = MakeTick(1);
    t1.mask = (1u << Link::kGoneShift) | (1u << (Link::kGoneShift + 2));
    // Tick 2: extra bit + gone bit together.
    Link::Tick t2 = MakeTick(2);
    t2.mask = 4u | (1u << (Link::kGoneShift + 1));
    CHECK(host.Push(t1));
    CHECK(host.Push(t2));

    client.Service(0, 2, kCount, true, [&](const void* data, int size) {
        CHECK(host.OnAck(kClientId, data, size, kCount, 0));
    });
    host.Service(0, true, false, [&](uint64_t, const void* data, int size) {
        CHECK(client.OnTicks(data, static_cast<size_t>(size), 0));
    });

    Link::Tick got1{}, got2{};
    CHECK(client.Pop(got1));
    CHECK(client.Pop(got2));
    CHECK(got1.mask == t1.mask);
    CHECK(got2.mask == t2.mask);
    CHECK(std::memcmp(&got1, &t1, sizeof(Link::Tick)) == 0);
    CHECK(std::memcmp(&got2, &t2, sizeof(Link::Tick)) == 0);
}

static void TestSkipPress() {
    constexpr uint64_t kClientId = 0x9102;
    constexpr int kClient = 2;
    constexpr int kCount = 3;

    Link::Host host;
    Link::Client client;
    client.Reset(0x12340001u, 1);

    // One press arrives once; ready flag stays unaffected.
    std::vector<uint8_t> saved;
    client.PressSkip();
    client.Service(16, kClient, kCount, true, [&](const void* data, int size) {
        const auto* raw = static_cast<const uint8_t*>(data);
        saved.assign(raw, raw + size);
        CHECK(host.OnAck(kClientId, data, static_cast<size_t>(size), kCount, 16));
    });
    // First packet establishes the peer, so a non-zero counter is only adopted.
    CHECK(!host.TakeSkip());
    CHECK(host.peer(kClient).ready);
    CHECK(host.peer(kClient).skips == 1);

    // A second press on the established peer arrives once.
    client.PressSkip();
    std::vector<uint8_t> second_pkt;
    client.Service(32, kClient, kCount, true, [&](const void* data, int size) {
        const auto* raw = static_cast<const uint8_t*>(data);
        second_pkt.assign(raw, raw + size);
        CHECK(host.OnAck(kClientId, data, static_cast<size_t>(size), kCount, 32));
    });
    CHECK(host.TakeSkip());
    CHECK(!host.TakeSkip());
    CHECK(host.peer(kClient).ready);
    CHECK(host.peer(kClient).skips == 2);

    // Repeated acks with the same counter don't count again.
    client.Service(200, kClient, kCount, false, [&](const void* data, int size) {
        CHECK(host.OnAck(kClientId, data, static_cast<size_t>(size), kCount, 200));
    });
    CHECK(!host.TakeSkip());
    CHECK(!host.peer(kClient).ready);

    // An overtaken (older seq) ack doesn't count.
    CHECK(host.OnAck(kClientId, saved.data(), saved.size(), kCount, 210));
    CHECK(!host.TakeSkip());
    CHECK(host.peer(kClient).skips == 2);
    CHECK(!host.peer(kClient).ready);

    // Counter wraps after 16 presses (from 2 through 15, 0, 1).
    for (int i = 0; i < 16; ++i) {
        client.PressSkip();
        uint64_t now = static_cast<uint64_t>(300 + i * 20);
        client.Service(now, kClient, kCount, true, [&](const void* data, int size) {
            CHECK(host.OnAck(kClientId, data, static_cast<size_t>(size), kCount, now));
        });
        CHECK(host.TakeSkip());
        CHECK(!host.TakeSkip());
    }
    CHECK(host.peer(kClient).skips == 2);

    // A new nonce with a non-zero counter only adopts it.
    client.Reset(0x12340002u, 1);
    client.PressSkip();
    client.Service(700, kClient, kCount, false, [&](const void* data, int size) {
        CHECK(host.OnAck(kClientId, data, static_cast<size_t>(size), kCount, 700));
    });
    CHECK(!host.TakeSkip());
    CHECK(host.peer(kClient).skips == 1);
    CHECK(!host.peer(kClient).ready);
}

static Link::Tick MakeRandomTick(std::mt19937& rng, int index, double nonzero_prob) {
    Link::Tick t{};
    uint8_t raw[sizeof(Link::Tick)]{};
    std::uniform_real_distribution<double> prob(0.0, 1.0);
    std::uniform_int_distribution<int> byte_dist(1, 255);
    for (size_t i = 0; i < sizeof(raw); ++i) {
        if (prob(rng) < nonzero_prob)
            raw[i] = static_cast<uint8_t>(byte_dist(rng));
    }
    std::memcpy(&t, raw, sizeof(t));
    t.index = index;
    return t;
}

static void TestEncodeDecodeRoundTripAndMalformed() {
    std::mt19937 rng(0xC0DEC0DEu);
    uint8_t buf[Link::kMaxEncodedTick];
    const double densities[] = {0.0, 0.02, 0.15, 0.5, 1.0};

    for (double d : densities) {
        for (int trial = 0; trial < 20; ++trial) {
            Link::Tick a = MakeRandomTick(rng, trial * 3 + 1, d);
            Link::Tick b = MakeRandomTick(rng, trial * 3 + 2, d);

            size_t len_a = Link::EncodeTick(a, nullptr, buf, sizeof(buf));
            CHECK(len_a > 0 && len_a <= Link::kMaxEncodedTick);
            if (len_a > 1) {
                uint8_t small_buf[Link::kMaxEncodedTick];
                CHECK(Link::EncodeTick(a, nullptr, small_buf, len_a - 1) == 0);
            }
            Link::Tick out_a{};
            CHECK(Link::DecodeTick(buf, len_a, nullptr, a.index, out_a) == len_a);
            CHECK(std::memcmp(&out_a, &a, sizeof(Link::Tick)) == 0);

            // Encoding ignores source index; DecodeTick restores the given index.
            size_t len_b = Link::EncodeTick(b, &a, buf, sizeof(buf));
            CHECK(len_b > 0 && len_b <= Link::kMaxEncodedTick);
            Link::Tick out_b{};
            CHECK(Link::DecodeTick(buf, len_b, &a, 999, out_b) == len_b);
            Link::Tick expected_b = b;
            expected_b.index = 999;
            CHECK(std::memcmp(&out_b, &expected_b, sizeof(Link::Tick)) == 0);
        }
    }

    // Every truncation of a valid multi-tick packet is refused with client state unchanged.
    Link::Tick seq[3];
    for (int i = 0; i < 3; ++i)
        seq[i] = MakeRandomTick(rng, 10 + i, 0.08);
    const Link::Tick* ptrs[3] = {&seq[0], &seq[1], &seq[2]};
    uint8_t pkt[Link::kMaxPacket];
    size_t payload = Link::EncodeTicks(ptrs, 3, pkt + sizeof(Link::Header),
                                       Link::kMaxPacket - sizeof(Link::Header));
    CHECK(payload > 0);
    Link::Header h{Link::kMagic, Link::kVersion, Link::kKindTicks, 3, Link::kTicksStarted, 0xABCD1234u, 10};
    std::memcpy(pkt, &h, sizeof(h));
    size_t total = sizeof(h) + payload;

    Link::Client client;
    client.Reset(h.nonce, 10);
    for (size_t cut = 0; cut < total; ++cut) {
        CHECK(!client.OnTicks(pkt, cut, 500));
        CHECK(!client.started());
        CHECK(client.next() == 10);
        CHECK(client.waiting() == 0);
        CHECK(client.heard() == 0);
    }
    CHECK(client.OnTicks(pkt, total, 500));
    CHECK(client.next() == 13);
    CHECK(client.waiting() == 3);

    // Random garbage never crashes or modifies client state.
    Link::Client fuzz;
    fuzz.Reset(0x11223344u, 1);
    std::uniform_int_distribution<size_t> size_dist(0, Link::kMaxPacket + 16);
    std::uniform_int_distribution<int> byte_dist(0, 255);
    std::vector<uint8_t> junk(Link::kMaxPacket + 16);
    for (int i = 0; i < 2000; ++i) {
        size_t sz = size_dist(rng);
        for (size_t j = 0; j < sz; ++j)
            junk[j] = static_cast<uint8_t>(byte_dist(rng));
        if (sz >= sizeof(Link::Header)) {
            Link::Header fh{};
            fh.magic = Link::kMagic;
            fh.version = Link::kVersion;
            fh.kind = Link::kKindTicks;
            fh.ticks = static_cast<uint8_t>(i % (Link::kTicksPerPacket + 2));
            fh.nonce = 0x11223344u;
            fh.first = 1;
            std::memcpy(junk.data(), &fh, sizeof(fh));
        }
        bool ok = fuzz.OnTicks(junk.data(), sz, 100);
        if (!ok) {
            CHECK(fuzz.next() == 1);
            CHECK(fuzz.waiting() == 0);
        }
    }
}

static void RunLossGapTest(const char* label, double drop_prob, uint32_t seed, uint64_t limit_ms,
                           bool worst_case) {
    constexpr uint64_t kClientId = 0xA002;
    constexpr int kClient = 2;
    constexpr int kCount = 3;
    constexpr int kTotalTicks = 3000;
    constexpr uint64_t kStepMs = 16;

    std::mt19937 gen(seed);
    std::vector<Link::Tick> stream;
    stream.reserve(kTotalTicks);
    if (worst_case) {
        for (int i = 1; i <= kTotalTicks; ++i)
            stream.push_back(MakeRandomTick(gen, i, 1.0));
    } else {
        Link::Tick cur{};
        cur.mask = 0xFFFCu; // players 2-15 active
        std::uniform_int_distribution<int> byte_dist(0, 255);
        std::uniform_int_distribution<int> off_dist(0, Link::kActionSize - 1);
        for (int i = 1; i <= kTotalTicks; ++i) {
            cur.index = i;
            cur.seed = static_cast<uint32_t>(i * 2654435761u);
            // A few bytes change per player each tick.
            for (int p = 0; p < 2; ++p) {
                for (int k = 0; k < 2; ++k)
                    cur.actions[p * Link::kActionSize + off_dist(gen)] = static_cast<uint8_t>(byte_dist(gen));
            }
            for (int p = 0; p < 14; ++p) {
                for (int k = 0; k < 2; ++k)
                    cur.extra[p][off_dist(gen)] = static_cast<uint8_t>(byte_dist(gen));
            }
            stream.push_back(cur);
        }
    }

    Link::Host host;
    Link::Client client;
    client.Reset(0x55AA1234u + seed, 1);

    FakeNetwork net(seed ^ 0x9E3779B9u);
    net.drop_prob = drop_prob;
    net.min_delay = 40;
    net.max_delay = 80; // 60 ms one way with 20 ms jitter

    int pushed = 0;
    int received = 0;
    uint64_t next_tick_ms = 0;
    uint64_t last_pop_at = 0;
    uint64_t max_gap = 0;
    uint64_t total_pkt_bytes = 0;
    uint64_t total_pkts = 0;

    for (uint64_t now = 0; now <= 160000; now += kStepMs) {
        while (pushed < kTotalTicks && now >= next_tick_ms) {
            ++pushed;
            CHECK(host.Push(stream[static_cast<size_t>(pushed - 1)]));
            next_tick_ms += (pushed % 3 == 0) ? 34 : 33;
        }

        net.Deliver(
            now,
            [&](uint64_t from, const void* data, size_t size) {
                host.OnAck(from, data, size, kCount, now);
            },
            [&](const void* data, size_t size) {
                client.OnTicks(data, size, now);
            });

        client.Service(now, kClient, kCount, true, [&](const void* data, int size) {
            net.Send(now, kClientId, true, data, size);
        });
        host.Service(now, true, false, [&](uint64_t, const void* data, int size) {
            if (CountTicksInPacket(data, size) > 0) {
                total_pkt_bytes += static_cast<uint64_t>(size);
                ++total_pkts;
            }
            net.Send(now, 1, false, data, size);
        });

        Link::Tick got{};
        while (client.Pop(got)) {
            ++received;
            CHECK(std::memcmp(&got, &stream[static_cast<size_t>(received - 1)], sizeof(Link::Tick)) == 0);
            if (received > 1 && now - last_pop_at > max_gap)
                max_gap = now - last_pop_at;
            last_pop_at = now;
        }

        if (received == kTotalTicks)
            break;
    }

    double mean_size = total_pkts > 0 ? static_cast<double>(total_pkt_bytes) / static_cast<double>(total_pkts) : 0.0;
    std::printf("%s: max_gap=%llu ms, mean_packet=%.1f bytes\n",
                label, static_cast<unsigned long long>(max_gap), mean_size);
    CHECK(received == kTotalTicks);
    CHECK(max_gap < limit_ms);
}

static void TestBlackoutBackoff() {
    constexpr uint64_t kClientId = 0xB002;
    constexpr int kClient = 2;
    constexpr int kCount = 3;

    Link::Host host;
    Link::Client client;
    client.Reset(0x76543210u, 1);

    // Establish a low RTT (~20 ms -> resend = kMinResendMs = 100 ms).
    CHECK(host.Push(MakeTick(1)));
    client.Service(0, kClient, kCount, true, [&](const void* data, int size) {
        CHECK(host.OnAck(kClientId, data, size, kCount, 0));
    });
    host.Service(0, true, false, [&](uint64_t, const void* data, int size) {
        CHECK(client.OnTicks(data, static_cast<size_t>(size), 0));
    });
    client.Service(20, kClient, kCount, true, [&](const void* data, int size) {
        CHECK(host.OnAck(kClientId, data, size, kCount, 20));
    });
    CHECK(host.peer(kClient).resend == Link::kMinResendMs);

    // Push tick 2 and send it at t=100, then enter a 3 s blackout (no acks delivered).
    CHECK(host.Push(MakeTick(2)));
    int resends = 0;
    std::vector<uint64_t> resend_times;
    host.Service(100, true, false, [&](uint64_t, const void* data, int size) {
        CHECK(CountTicksInPacket(data, size) > 0);
    });
    for (uint64_t now = 116; now <= 3100; now += 16) {
        host.Service(now, true, false, [&](uint64_t, const void* data, int size) {
            if (CountTicksInPacket(data, size) > 0) {
                ++resends;
                resend_times.push_back(now);
            }
        });
    }
    // Backoff sequence: 100 -> 200 -> 400 -> 500 -> 500 -> 500 -> 500 -> 500 (at most 8 resends in 3 s).
    CHECK(resends >= 5 && resends <= 8);
    CHECK(resend_times.size() >= 3);
    CHECK(resend_times[1] - resend_times[0] >= 200);
    CHECK(resend_times[2] - resend_times[1] >= 400);
    CHECK(host.peer(kClient).resend == Link::kResendMs);
}

int main() {
    TestLossyLateJoin();
    TestNoLossCatchUpSpeed(10, 30, 5000);
    TestNoLossCatchUpSpeed(130, 200, 8000);
    TestHighRttDoesNotRepeatWindow();
    TestFirstTickAfterQuietSpellSentOnce();
    TestBlackoutAndNonceRestart();
    TestMalformedPacketsAndIndexJump();
    TestLossyDualClientInput();
    TestSeqOrderingAndWrap();
    TestInputValidationAndEmptyList();
    TestNonceDropAndResetClearActions();
    TestActionTimeoutAndRecovery();
    TestClientSendingRate();
    TestReadyAndBacklog();
    TestReadyCountTimeoutAndReconnect();
    TestShouldWait();
    TestNoWaitForRepair();
    TestLeaving();
    TestVersion3RefusedAndSizes();
    TestAdvanceStallAndHealthyVsSilent();
    TestHereAndSilent();
    TestQuietAndRest();
    TestShouldWaitStopsAtWaitSilentMs();
    TestGoneMaskRoundTrip();
    TestEightPlayersAndGoneBit7();
    TestSkipPress();
    TestEncodeDecodeRoundTripAndMalformed();
    RunLossGapTest("16p 1% loss", 0.01, 10001u, 250, false);
    RunLossGapTest("16p 5% loss", 0.05, 10005u, 400, false);
    // Nothing repeats here, so the bound is a tick lost twice in a row: two resend timeouts and the way there.
    RunLossGapTest("worst-case 5% loss", 0.05, 20005u, 1000, true);
    TestBlackoutBackoff();
    std::printf("tick link: all checks passed\n");
    return 0;
}
