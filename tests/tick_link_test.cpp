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
                                     uint32_t seq, const std::vector<Link::Input>& inputs) {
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

        host.Service(now, true, [&](uint64_t, const void* data, int size) {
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
            client.Service(now, kClient, kCount, [&](const void* data, int size) {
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

        client.Service(now, kClient, kCount, [&](const void* data, int size) {
            net.Send(now, kClientId, true, data, size);
        });
        host.Service(now, true, [&](uint64_t, const void* data, int size) {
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

        client.Service(now, kClient, kCount, [&](const void* data, int size) {
            net.Send(now, kClientId, true, data, size);
        });
        host.Service(now, true, [&](uint64_t, const void* data, int size) {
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
    client.Service(0, kClient, kCount, [&](const void* data, int size) {
        CHECK(host.OnAck(kClientId, data, size, kCount, 0));
    });
    host.Service(0, true, [&](uint64_t, const void* data, int size) {
        CHECK(client.OnTicks(data, static_cast<size_t>(size), 0));
    });
    client.Service(16, kClient, kCount, [&](const void* data, int size) {
        CHECK(host.OnAck(kClientId, data, size, kCount, 16));
    });
    CHECK(host.peer(kClient).next == 6);

    // Quiet spell of several seconds with periodic keepalives.
    for (uint64_t now = 100; now <= 4000; now += 100) {
        client.Service(now, kClient, kCount, [&](const void* data, int size) {
            CHECK(host.OnAck(kClientId, data, size, kCount, now));
        });
        host.Service(now, true, [&](uint64_t, const void*, int) {});
    }

    // Push a single new tick and service twice back-to-back.
    CHECK(host.Push(MakeTick(6)));

    int first_call_ticks = 0;
    host.Service(4016, true, [&](uint64_t, const void* data, int size) {
        first_call_ticks += CountTicksInPacket(data, size);
    });
    CHECK(first_call_ticks == 1);

    int second_call_ticks = 0;
    host.Service(4032, true, [&](uint64_t, const void* data, int size) {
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

        client.Service(now, kClient, kCount, [&](const void* data, int size) {
            if (saved_old_ack.empty() && received >= 10) {
                const auto* raw = static_cast<const uint8_t*>(data);
                saved_old_ack.assign(raw, raw + size);
            }
            net.Send(now, kClientId, true, data, size);
        });
        host.Service(now, true, [&](uint64_t, const void* data, int size) {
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
    client.Service(10000, kClient, kCount, [&](const void* data, int size) {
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
        client.Service(now, kClient, kCount, [&](const void* data, int size) {
            net.Send(now, kClientId, true, data, size);
        });
        host.Service(now, true, [&](uint64_t, const void* data, int size) {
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
    Link::Ack good_ack{Link::kMagic, Link::kVersion, Link::kKindAck, 2, 3, 0x99887766u, 1, 1, 0, {}};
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
    bad.client = 4;
    CHECK(!host.OnAck(10, &bad, sizeof(bad), 5, 100));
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
    host.Service(202, true, [&](uint64_t, const void* data, int) {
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
    std::vector<uint8_t> truncated(sizeof(Link::Header) + sizeof(Link::Tick) - 1);
    bad_hdr = good_hdr;
    bad_hdr.ticks = 1;
    std::memcpy(truncated.data(), &bad_hdr, sizeof(bad_hdr));
    CHECK(!client.OnTicks(truncated.data(), truncated.size(), 100));

    // An index range past the end of int, and a tick whose own index disagrees with the header (taken as a packet, but not as a tick).
    std::vector<uint8_t> one(sizeof(Link::Header) + sizeof(Link::Tick));
    bad_hdr = good_hdr;
    bad_hdr.ticks = 1;
    bad_hdr.first = INT32_MAX;
    std::memcpy(one.data(), &bad_hdr, sizeof(bad_hdr));
    CHECK(!client.OnTicks(one.data(), one.size(), 100));
    {
        Link::Client other;
        other.Reset(good_hdr.nonce, 1);
        const Link::Tick wrong = MakeTick(2);
        bad_hdr.first = 1;
        std::memcpy(one.data(), &bad_hdr, sizeof(bad_hdr));
        std::memcpy(one.data() + sizeof(bad_hdr), &wrong, sizeof(wrong));
        CHECK(other.OnTicks(one.data(), one.size(), 100));
        CHECK(other.next() == 1 && other.waiting() == 0);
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

        c1.Service(now, 1, kCount, [&](const void* data, int size) {
            net1.Send(now, kClient1Id, true, data, size);
        });
        c2.Service(now, 2, kCount, [&](const void* data, int size) {
            net2.Send(now, kClient2Id, true, data, size);
        });
        host.Service(now, true, [&](uint64_t target, const void* data, int size) {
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

    // inputs = 5 (> kMaxPlayers): rejected without changing state.
    Link::Ack too_many{Link::kMagic, Link::kVersion, Link::kKindAck, 1, 3, 0x11111111u, 1, 8, 5, {}};
    std::vector<uint8_t> pm(sizeof(Link::Ack) + 5 * sizeof(Link::Input));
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
    client.Service(0, 1, 3, send);
    CHECK(sent_count == 1);

    // With unchanged action and no ticks, only the kAckMs interval sends.
    for (uint64_t now = 16; now < Link::kAckMs; now += 16) {
        client.SetAction(1, act); // identical bytes do not mark changed
        client.Service(now, 1, 3, send);
    }
    CHECK(sent_count == 1);
    client.Service(Link::kAckMs, 1, 3, send);
    CHECK(sent_count == 2);

    // Changed action sends at once on the next clock step.
    FillAction(act, 1, 2);
    client.SetAction(1, act);
    client.Service(Link::kAckMs + 16, 1, 3, send);
    CHECK(sent_count == 3);

    // Several changes within the same `now` cost at most one packet.
    FillAction(act, 1, 3);
    client.SetAction(1, act);
    client.Service(Link::kAckMs + 16, 1, 3, send);
    FillAction(act, 1, 4);
    client.SetAction(1, act);
    client.Service(Link::kAckMs + 16, 1, 3, send);
    CHECK(sent_count == 3);

    // Sent on the next clock step with the latest bytes.
    uint8_t sent_action[Link::kActionSize]{};
    client.Service(Link::kAckMs + 32, 1, 3, [&](const void* data, int size) {
        CHECK(size == static_cast<int>(sizeof(Link::Ack) + sizeof(Link::Input)));
        Link::Input in{};
        std::memcpy(&in, static_cast<const uint8_t*>(data) + sizeof(Link::Ack), sizeof(in));
        std::memcpy(sent_action, in.action, Link::kActionSize);
        send(data, size);
    });
    CHECK(sent_count == 4);
    CHECK(std::memcmp(sent_action, act, Link::kActionSize) == 0);

    // Reset clears actions and seq.
    client.Reset(0x88888888u, 1);
    client.Service(200, 1, 3, [&](const void* data, int size) {
        CHECK(size == static_cast<int>(sizeof(Link::Ack)));
        Link::Ack ack{};
        std::memcpy(&ack, data, sizeof(ack));
        CHECK(ack.seq == 1);
        CHECK(ack.inputs == 0);
    });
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
    std::printf("tick link: all checks passed\n");
    return 0;
}
