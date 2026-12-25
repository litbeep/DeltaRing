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
    return t;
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
    Link::Ack good_ack{Link::kMagic, Link::kVersion, Link::kKindAck, 2, 3, 0x99887766u, 1};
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
    bad.client = 1;
    CHECK(!host.OnAck(10, &bad, sizeof(bad), 3, 100));
    bad = good_ack;
    bad.client = 4;
    CHECK(!host.OnAck(10, &bad, sizeof(bad), 5, 100));
    CHECK(!host.peer(2).connected);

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

int main() {
    TestLossyLateJoin();
    TestNoLossCatchUpSpeed(10, 30, 5000);
    TestNoLossCatchUpSpeed(130, 200, 8000);
    TestHighRttDoesNotRepeatWindow();
    TestFirstTickAfterQuietSpellSentOnce();
    TestBlackoutAndNonceRestart();
    TestMalformedPacketsAndIndexJump();
    std::printf("tick link: all checks passed\n");
    return 0;
}
