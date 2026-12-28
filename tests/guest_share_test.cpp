#include "mcc/online/GuestShare.h"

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

namespace GuestShare = MCC::Online::GuestShare;

struct WirePacket {
    uint64_t deliver_at = 0;
    uint64_t from = 0;
    uint64_t to = 0;
    std::vector<uint8_t> bytes;
};

struct FakeNetwork {
    std::mt19937 rng;
    double drop_prob = 0.0;
    uint64_t min_delay = 10;
    uint64_t max_delay = 50;
    int sent_count = 0;
    std::vector<WirePacket> queue;

    explicit FakeNetwork(uint32_t seed) : rng(seed) {}

    void Send(uint64_t now, uint64_t from, uint64_t to, const void* data, int size) {
        ++sent_count;
        std::uniform_real_distribution<double> uni(0.0, 1.0);
        if (uni(rng) < drop_prob)
            return;
        std::uniform_int_distribution<uint64_t> delay(min_delay, max_delay);
        WirePacket pkt;
        pkt.deliver_at = now + delay(rng);
        pkt.from = from;
        pkt.to = to;
        const auto* raw = static_cast<const uint8_t*>(data);
        pkt.bytes.assign(raw, raw + size);
        queue.push_back(std::move(pkt));
    }

    template<class Deliver>
    void DeliverDue(uint64_t now, Deliver&& on_packet) {
        std::vector<WirePacket> due;
        size_t write = 0;
        for (size_t i = 0; i < queue.size(); ++i) {
            if (queue[i].deliver_at <= now)
                due.push_back(std::move(queue[i]));
            else {
                if (write != i)
                    queue[write] = std::move(queue[i]);
                ++write;
            }
        }
        queue.resize(write);

        std::shuffle(due.begin(), due.end(), rng);
        for (const auto& pkt : due)
            on_packet(pkt.from, pkt.to, pkt.bytes.data(), pkt.bytes.size());
    }
};

static void StepAll(GuestShare::Share* nodes, const uint64_t* ids, int count, FakeNetwork& net, uint64_t now) {
    net.DeliverDue(now, [&](uint64_t from, uint64_t to, const void* data, size_t size) {
        for (int i = 0; i < count; ++i) {
            if (ids[i] == to)
                nodes[i].OnPacket(from, data, size);
        }
    });
    for (int i = 0; i < count; ++i) {
        nodes[i].Service(now, [&](uint64_t to, const void* data, int size) {
            net.Send(now, ids[i], to, data, size);
        });
    }
}

static void SetupPeers(GuestShare::Share* nodes, const uint64_t* ids, int count) {
    for (int i = 0; i < count; ++i) {
        uint64_t peers[GuestShare::kMaxPeers]{};
        int p = 0;
        for (int j = 0; j < count; ++j) {
            if (i != j)
                peers[p++] = ids[j];
        }
        nodes[i].SetPeers(peers, p);
    }
}

static void TestNoGuestsNoTraffic() {
    const uint64_t ids[3] = {100, 200, 300};
    const uint64_t xuids[3] = {1000, 2000, 3000};
    GuestShare::Share nodes[3];
    SetupPeers(nodes, ids, 3);
    for (int i = 0; i < 3; ++i)
        nodes[i].SetOwn(xuids[i], {0, 0}, 100);

    FakeNetwork net(1);
    for (uint64_t now = 100; now <= 60000; now += 100)
        StepAll(nodes, ids, 3, net, now);

    CHECK(net.sent_count == 0);
    for (int i = 0; i < 3; ++i)
        CHECK(nodes[i].Version() == 0);
}

static void TestTwoPeersBasicAndChange() {
    const uint64_t ids[2] = {10, 20};
    const uint64_t xuids[2] = {1001, 2002};
    GuestShare::Share nodes[2];
    SetupPeers(nodes, ids, 2);
    nodes[0].SetOwn(xuids[0], {1, 0x01}, 500);
    nodes[1].SetOwn(xuids[1], {0, 0x00}, 500);

    FakeNetwork net(2);
    uint64_t now = 500;
    for (; now <= 2000; now += 20)
        StepAll(nodes, ids, 2, net, now);

    CHECK(nodes[1].Of(xuids[0]) == (GuestShare::Guests{1, 0x01}));
    CHECK(nodes[0].Of(xuids[1]) == (GuestShare::Guests{0, 0x00}));

    // After convergence, only 10 s refreshes from the peer with guests.
    int before = net.sent_count;
    for (; now <= 32000; now += 100)
        StepAll(nodes, ids, 2, net, now);
    int refresh_sent = net.sent_count - before;
    CHECK(refresh_sent >= 2 && refresh_sent <= 4);

    // Change guest count and pad bits.
    nodes[0].SetOwn(xuids[0], {3, 0x05}, now);
    for (uint64_t end = now + 1000; now <= end; now += 20)
        StepAll(nodes, ids, 2, net, now);
    CHECK(nodes[1].Of(xuids[0]) == (GuestShare::Guests{3, 0x05}));

    // Back to 0 guests.
    nodes[0].SetOwn(xuids[0], {0, 0x00}, now);
    for (uint64_t end = now + 1000; now <= end; now += 20)
        StepAll(nodes, ids, 2, net, now);
    CHECK(nodes[1].Of(xuids[0]) == (GuestShare::Guests{0, 0x00}));
}

static void TestThreePeersLossy() {
    const uint64_t ids[3] = {1, 2, 3};
    const uint64_t xuids[3] = {11, 22, 33};
    const GuestShare::Guests want[3] = {{2, 0x03}, {0, 0x00}, {1, 0x00}};

    for (double loss : {0.3, 0.5}) {
        GuestShare::Share nodes[3];
        SetupPeers(nodes, ids, 3);
        for (int i = 0; i < 3; ++i)
            nodes[i].SetOwn(xuids[i], want[i], 1000);

        FakeNetwork net(static_cast<uint32_t>(loss * 100) + 7);
        net.drop_prob = loss;
        net.min_delay = 10;
        net.max_delay = 80;

        for (uint64_t now = 1000; now <= 30000; now += 20)
            StepAll(nodes, ids, 3, net, now);

        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) {
                if (i != j)
                    CHECK(nodes[i].Of(xuids[j]) == want[j]);
            }
        }
    }
}

static void TestSilentPeerBackoff() {
    const uint64_t peer = 99;
    GuestShare::Share self;
    self.SetPeers(&peer, 1);
    self.SetOwn(12345, {1, 1}, 0);

    int sent = 0;
    for (uint64_t now = 0; now < 600000; now += 50) {
        self.Service(now, [&](uint64_t to, const void*, int) {
            CHECK(to == peer);
            ++sent;
        });
    }
    CHECK(sent > 0 && sent < 25);
}

static void TestPeerLeaveAndRestart() {
    const uint64_t ids[2] = {10, 20};
    const uint64_t xuids[2] = {100, 200};
    GuestShare::Share a, b;
    a.SetPeers(&ids[1], 1);
    b.SetPeers(&ids[0], 1);
    a.SetOwn(xuids[0], {0, 0}, 1000);
    b.SetOwn(xuids[1], {2, 0x02}, 1000);

    FakeNetwork net(5);
    GuestShare::Share pair[2] = {a, b};
    for (uint64_t now = 1000; now <= 2000; now += 20)
        StepAll(pair, ids, 2, net, now);
    CHECK(pair[0].Of(xuids[1]) == (GuestShare::Guests{2, 0x02}));

    // Peer leaves: guests forgotten and Version changes.
    uint32_t ver_before = pair[0].Version();
    pair[0].SetPeers(nullptr, 0);
    CHECK(pair[0].Of(xuids[1]) == (GuestShare::Guests{0, 0}));
    CHECK(pair[0].Version() != ver_before);

    // Peer returns with a restarted Share (later now, different guests).
    pair[0].SetPeers(&ids[1], 1);
    GuestShare::Share b_new;
    b_new.SetPeers(&ids[0], 1);
    b_new.SetOwn(xuids[1], {1, 0x01}, 50000);
    pair[1] = b_new;

    for (uint64_t now = 50000; now <= 52000; now += 20)
        StepAll(pair, ids, 2, net, now);
    CHECK(pair[0].Of(xuids[1]) == (GuestShare::Guests{1, 0x01}));

    // Also restarted while still listed as a peer (same id, later now).
    GuestShare::Share b_new2;
    b_new2.SetPeers(&ids[0], 1);
    b_new2.SetOwn(xuids[1], {3, 0x07}, 90000);
    pair[1] = b_new2;
    for (uint64_t now = 90000; now <= 92000; now += 20)
        StepAll(pair, ids, 2, net, now);
    CHECK(pair[0].Of(xuids[1]) == (GuestShare::Guests{3, 0x07}));
}

static void TestOldRevisionAndInvalidPackets() {
    const uint64_t peer = 42;
    const uint64_t own_xuid = 777;
    GuestShare::Share self;
    self.SetPeers(&peer, 1);
    self.SetOwn(own_xuid, {0, 0}, 100);

    GuestShare::Packet good{};
    good.magic = GuestShare::kMagic;
    good.version = GuestShare::kVersion;
    good.count = 2;
    good.pads = 0x07; // extra bit must be masked to 0x03
    good.pad = 0;
    good.xuid = 888;
    good.revision = 1000;
    good.heard = 0;

    self.OnPacket(peer, &good, sizeof(good));
    CHECK(self.Of(888) == (GuestShare::Guests{2, 0x03}));

    // Old reordered revision ignored.
    auto old = good;
    old.revision = 999;
    old.count = 1;
    old.pads = 0;
    self.OnPacket(peer, &old, sizeof(old));
    CHECK(self.Of(888) == (GuestShare::Guests{2, 0x03}));

    // Wrong size, magic, version, sender, own xuid, xuid 0, count 4 ignored.
    auto bad = good;
    bad.revision = 1001;
    bad.count = 3;

    self.OnPacket(peer, nullptr, sizeof(bad));
    self.OnPacket(peer, &bad, sizeof(bad) - 1);
    self.OnPacket(peer, &bad, sizeof(bad) + 1);
    self.OnPacket(9999, &bad, sizeof(bad));

    auto wrong = bad;
    wrong.magic ^= 1;
    self.OnPacket(peer, &wrong, sizeof(wrong));

    wrong = bad;
    wrong.version = GuestShare::kVersion + 1;
    self.OnPacket(peer, &wrong, sizeof(wrong));

    wrong = bad;
    wrong.xuid = own_xuid;
    self.OnPacket(peer, &wrong, sizeof(wrong));

    wrong = bad;
    wrong.xuid = 0;
    self.OnPacket(peer, &wrong, sizeof(wrong));

    wrong = bad;
    wrong.count = 4;
    self.OnPacket(peer, &wrong, sizeof(wrong));

    CHECK(self.Of(888) == (GuestShare::Guests{2, 0x03}));
}

static void TestDuplicateXuidFirstPeerWins() {
    const uint64_t peers[2] = {10, 20};
    GuestShare::Share self;
    self.SetPeers(peers, 2);
    self.SetOwn(1, {0, 0}, 10);

    GuestShare::Packet p1{GuestShare::kMagic, GuestShare::kVersion, 1, 0x01, 0, 500, 10, 0};
    GuestShare::Packet p2{GuestShare::kMagic, GuestShare::kVersion, 3, 0x07, 0, 500, 10, 0};
    self.OnPacket(peers[1], &p2, sizeof(p2));
    self.OnPacket(peers[0], &p1, sizeof(p1));
    CHECK(self.Of(500) == (GuestShare::Guests{1, 0x01}));
}

int main() {
    TestNoGuestsNoTraffic();
    TestTwoPeersBasicAndChange();
    TestThreePeersLossy();
    TestSilentPeerBackoff();
    TestPeerLeaveAndRestart();
    TestOldRevisionAndInvalidPackets();
    TestDuplicateXuidFirstPeerWins();
    std::puts("guest_share_test: PASS");
    return 0;
}
