#include "mcc/online/Roster.h"

#include <algorithm>
#include <array>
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

namespace Roster = MCC::Online::Roster;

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

        // Shuffle packets arriving in the same step to exercise reordering.
        std::shuffle(due.begin(), due.end(), rng);
        for (const WirePacket& pkt : due)
            on_packet(pkt.from, pkt.to, pkt.bytes.data(), pkt.bytes.size());
    }
};

static std::array<uint64_t, Roster::kMaxMachines> MakeIds(uint64_t base) {
    std::array<uint64_t, Roster::kMaxMachines> ids{};
    for (int i = 0; i < Roster::kMaxMachines; ++i)
        ids[i] = base + 1 + static_cast<uint64_t>(i);
    return ids;
}

static Roster::Packet MakeReport(uint8_t machine, uint8_t machines, Roster::Stage stage,
                                 uint8_t own_count, uint32_t client_nonce, uint32_t host_nonce,
                                 const uint8_t* counts = nullptr) {
    Roster::Packet p{};
    p.magic = Roster::kMagic;
    p.version = Roster::kVersion;
    p.kind = Roster::kKindReport;
    p.machine = machine;
    p.machines = machines;
    p.stage = static_cast<uint8_t>(stage);
    if (counts) {
        for (int i = 0; i < machines; ++i)
            p.counts[i] = counts[i];
    } else {
        p.counts[machine] = own_count;
    }
    p.client_nonce = client_nonce;
    p.host_nonce = host_nonce;
    return p;
}

static Roster::Packet MakeTable(uint8_t host, uint8_t machines, Roster::Stage stage,
                                const uint8_t* counts, uint32_t client_nonce, uint32_t host_nonce) {
    Roster::Packet p{};
    p.magic = Roster::kMagic;
    p.version = Roster::kVersion;
    p.kind = Roster::kKindTable;
    p.machine = host;
    p.machines = machines;
    p.stage = static_cast<uint8_t>(stage);
    if (counts) {
        for (int i = 0; i < machines; ++i)
            p.counts[i] = counts[i];
    }
    p.client_nonce = client_nonce;
    p.host_nonce = host_nonce;
    return p;
}

static void CheckConsistentUsable(const Roster::Agreement* nodes, int machines,
                                  const uint64_t* ids) {
    int ref_total = -1;
    int ref_locals[Roster::kMaxMachines]{};
    uint32_t ref_masks[Roster::kMaxMachines]{};

    for (int i = 0; i < machines; ++i) {
        if (!nodes[i].Usable()) {
            CHECK(nodes[i].total() == 0);
            CHECK(nodes[i].locals() == 1);
            CHECK(nodes[i].Guest(1) == -1);
            CHECK(nodes[i].GuestMask(ids[i]) == 0);
            continue;
        }

        int total = nodes[i].total();
        CHECK(total >= machines && total <= Roster::kMaxPlayers);
        if (ref_total < 0) {
            ref_total = total;
            for (int m = 0; m < machines; ++m)
                ref_masks[m] = nodes[i].GuestMask(ids[m]);
        } else {
            CHECK(total == ref_total);
            for (int m = 0; m < machines; ++m)
                CHECK(nodes[i].GuestMask(ids[m]) == ref_masks[m]);
        }

        ref_locals[i] = nodes[i].locals();
        CHECK(ref_locals[i] >= 1 && ref_locals[i] <= Roster::kMaxLocals);
        uint32_t own_guests = 0;
        for (int slot = 1; slot < ref_locals[i]; ++slot) {
            int g = nodes[i].Guest(slot);
            CHECK(g >= machines && g < total);
            CHECK((own_guests & (1u << g)) == 0);
            own_guests |= (1u << g);
        }
        CHECK(nodes[i].Guest(ref_locals[i]) == -1);
        CHECK(own_guests == nodes[i].GuestMask(ids[i]));
    }

    if (ref_total < 0)
        return;

    // If every machine is usable, check that player numbers are unique and complete 0..total-1.
    bool all_usable = true;
    for (int i = 0; i < machines; ++i) {
        if (!nodes[i].Usable())
            all_usable = false;
    }
    if (all_usable) {
        uint32_t used = 0;
        for (int i = 0; i < machines; ++i) {
            CHECK((used & (1u << i)) == 0);
            used |= (1u << i);
            uint32_t gm = nodes[i].GuestMask(ids[i]);
            CHECK((used & gm) == 0);
            used |= gm;
        }
        CHECK(used == ((1u << ref_total) - 1u));
    }
}

static void TestLossySimulation() {
    std::mt19937 master(20261225u);
    std::uniform_int_distribution<int> local_dist(1, 4);
    std::uniform_real_distribution<double> loss_dist(0.0, 0.40);
    std::uniform_real_distribution<double> dup_dist(0.0, 0.25);

    for (int machines = 2; machines <= 4; ++machines) {
        for (int trial = 0; trial < 40; ++trial) {
            auto ids = MakeIds(0x1000u + static_cast<uint64_t>(trial) * 16u);
            int host_idx = trial % machines;
            int locals[4]{};
            for (int i = 0; i < machines; ++i)
                locals[i] = (trial % 5 == 0) ? 1 : local_dist(master);

            Roster::Agreement nodes[4];
            for (int i = 0; i < machines; ++i)
                nodes[i].Reset(ids.data(), machines, i, host_idx, locals[i],
                               1000u + static_cast<uint32_t>(trial * 10 + i));

            FakeNetwork net(master());
            net.drop_prob = loss_dist(master);
            net.dup_prob = dup_dist(master);
            net.min_delay = 0;
            net.max_delay = 120;

            for (uint64_t now = 0; now <= 15000; now += 10) {
                net.DeliverDue(now, [&](uint64_t from, uint64_t to, const void* data, size_t size) {
                    for (int i = 0; i < machines; ++i) {
                        if (ids[i] != to)
                            continue;
                        nodes[i].OnPacket(from, data, size, now,
                                          [&](uint64_t reply_to, const void* rdata, int rsize) {
                                              net.Send(now, ids[i], reply_to, rdata, rsize);
                                          });
                    }
                });

                for (int i = 0; i < machines; ++i) {
                    nodes[i].Service(now, [&](uint64_t to, const void* data, int size) {
                        net.Send(now, ids[i], to, data, size);
                    });
                }

                CheckConsistentUsable(nodes, machines, ids.data());
            }

            // Expected table: everyone gets 1, then guests in machine order up to kMaxPlayers.
            int expected[Roster::kMaxMachines]{};
            int exp_total = 0;
            for (int i = 0; i < machines; ++i) {
                expected[i] = 1;
                ++exp_total;
            }
            for (int i = 0; i < machines && exp_total < Roster::kMaxPlayers; ++i) {
                int give = (std::min)(locals[i] - 1, Roster::kMaxPlayers - exp_total);
                expected[i] += give;
                exp_total += give;
            }

            for (int i = 0; i < machines; ++i) {
                CHECK(nodes[i].stage() == Roster::Stage::Committed);
                CHECK(nodes[i].Usable());
                CHECK(nodes[i].total() == exp_total);
                CHECK(nodes[i].locals() == expected[i]);
            }
        }
    }
}

static void TestConfirmationsDroppedThenSettle() {
    auto ids = MakeIds(0x2000u);
    Roster::Agreement host, client;
    host.Reset(ids.data(), 2, 0, 0, 2, 100);
    client.Reset(ids.data(), 2, 1, 0, 1, 200);

    // Exchange reports/tables, dropping any report carrying Stage::Proposed.
    for (uint64_t now = 0; now < 1000; now += 200) {
        client.Service(now, [&](uint64_t, const void* data, int size) {
            Roster::Packet p{};
            std::memcpy(&p, data, sizeof(p));
            if (p.stage == static_cast<uint8_t>(Roster::Stage::Proposed))
                return;
            host.OnPacket(ids[1], data, static_cast<size_t>(size), now,
                          [&](uint64_t, const void* rdata, int rsize) {
                              client.OnPacket(ids[0], rdata, static_cast<size_t>(rsize), now,
                                              [&](uint64_t, const void*, int) {});
                          });
        });
        CHECK(!client.Usable());
        CHECK(client.total() == 0);
        CHECK(client.Guest(1) == -1);
    }

    CHECK(host.stage() == Roster::Stage::Proposed);
    CHECK(client.stage() == Roster::Stage::Proposed);
    CHECK(!host.Usable());
    CHECK(!client.Usable());

    host.Settle();
    CHECK(host.stage() == Roster::Stage::Committed);
    CHECK(host.Usable());
    CHECK(host.total() == 2);
    CHECK(host.locals() == 1);
    CHECK(host.Guest(1) == -1);
    CHECK(host.GuestMask(ids[0]) == 0);

    // The client takes the host's final table, without guests.
    client.Service(1200, [&](uint64_t, const void* data, int size) {
        host.OnPacket(ids[1], data, static_cast<size_t>(size), 1200,
                      [&](uint64_t, const void* rdata, int rsize) {
                          client.OnPacket(ids[0], rdata, static_cast<size_t>(rsize), 1200,
                                          [&](uint64_t, const void*, int) {});
                      });
    });
    CHECK(host.total() == 2);
    CHECK(client.Usable());
    CHECK(client.total() == 2);
    CHECK(client.GuestMask(ids[0]) == 0);
}

static void TestSettleWhileProposedInFlight() {
    auto ids = MakeIds(0x3000u);
    Roster::Agreement host, client;
    host.Reset(ids.data(), 2, 0, 0, 2, 111);
    client.Reset(ids.data(), 2, 1, 0, 1, 222);

    // First round fetches host nonce.
    client.Service(0, [&](uint64_t, const void* data, int size) {
        host.OnPacket(ids[1], data, static_cast<size_t>(size), 0,
                      [&](uint64_t, const void* rdata, int rsize) {
                          client.OnPacket(ids[0], rdata, static_cast<size_t>(rsize), 0,
                                          [&](uint64_t, const void*, int) {});
                      });
    });

    // Second report gets Proposed [2, 1], held on the wire.
    std::vector<uint8_t> in_flight_proposed;
    client.Service(200, [&](uint64_t, const void* data, int size) {
        host.OnPacket(ids[1], data, static_cast<size_t>(size), 200,
                      [&](uint64_t, const void* rdata, int rsize) {
                          const auto* raw = static_cast<const uint8_t*>(rdata);
                          in_flight_proposed.assign(raw, raw + rsize);
                      });
    });
    CHECK(host.stage() == Roster::Stage::Proposed);
    CHECK(!in_flight_proposed.empty());

    // Host settles before the Proposed table arrives at the client.
    host.Settle();
    CHECK(host.stage() == Roster::Stage::Committed);
    CHECK(host.total() == 2);

    // Case A: client receives Committed [1, 1] first, then late Proposed [2, 1].
    client.Service(400, [&](uint64_t, const void* data, int size) {
        host.OnPacket(ids[1], data, static_cast<size_t>(size), 400,
                      [&](uint64_t, const void* rdata, int rsize) {
                          CHECK(client.OnPacket(ids[0], rdata, static_cast<size_t>(rsize), 400,
                                                [&](uint64_t, const void*, int) {}));
                      });
    });
    CHECK(client.stage() == Roster::Stage::Committed);
    CHECK(client.Usable());
    CHECK(client.total() == 2);
    CHECK(!client.OnPacket(ids[0], in_flight_proposed.data(), in_flight_proposed.size(), 450,
                           [&](uint64_t, const void*, int) {}));
    CHECK(client.stage() == Roster::Stage::Committed);
    CHECK(client.total() == 2);

    // Case B: client receives Proposed [2, 1] first, then Committed [1, 1].
    Roster::Agreement client2;
    client2.Reset(ids.data(), 2, 1, 0, 1, 222);
    CHECK(client2.OnPacket(ids[0], in_flight_proposed.data(), in_flight_proposed.size(), 300,
                           [&](uint64_t, const void*, int) {}));
    CHECK(client2.stage() == Roster::Stage::Proposed);
    CHECK(!client2.Usable());
    const uint8_t one_each[2] = {1, 1};
    auto committed = MakeTable(0, 2, Roster::Stage::Committed, one_each, 222, 111);
    CHECK(client2.OnPacket(ids[0], &committed, sizeof(committed), 350,
                           [&](uint64_t, const void*, int) {}));
    CHECK(client2.Usable());
    CHECK(client2.total() == 2);
    // Nothing changes a committed table.
    const uint8_t with_guest[2] = {2, 1};
    auto other = MakeTable(0, 2, Roster::Stage::Committed, with_guest, 222, 111);
    CHECK(!client2.OnPacket(ids[0], &other, sizeof(other), 360, [&](uint64_t, const void*, int) {}));
    CHECK(client2.total() == 2);
}

static void TestPreviousLoadPackets() {
    auto ids = MakeIds(0x4000u);
    Roster::Agreement host, client;
    host.Reset(ids.data(), 2, 0, 0, 1, 500);
    client.Reset(ids.data(), 2, 1, 0, 1, 600);

    // Old report from earlier load (different host nonce) does not get counted.
    int replies = 0;
    auto old_report = MakeReport(1, 2, Roster::Stage::Pending, 2, 599, 499);
    CHECK(host.OnPacket(ids[1], &old_report, sizeof(old_report), 0,
                        [&](uint64_t to, const void* rdata, int rsize) {
                            CHECK(to == ids[1]);
                            Roster::Packet reply{};
                            std::memcpy(&reply, rdata, static_cast<size_t>(rsize));
                            CHECK(reply.stage == static_cast<uint8_t>(Roster::Stage::Pending));
                            CHECK(reply.host_nonce == 500);
                            CHECK(reply.client_nonce == 599);
                            ++replies;
                        }));
    CHECK(replies == 1);
    CHECK(host.heard());
    CHECK(host.guests_possible());
    CHECK(host.stage() == Roster::Stage::Pending);

    // Old table from earlier load is ignored by the client.
    const uint8_t tbl[2] = {2, 1};
    auto old_table = MakeTable(0, 2, Roster::Stage::Committed, tbl, 599, 500);
    CHECK(!client.OnPacket(ids[0], &old_table, sizeof(old_table), 10,
                           [&](uint64_t, const void*, int) {}));
    CHECK(!client.heard());
    CHECK(client.stage() == Roster::Stage::Pending);

    // Current client completes with host nonce 500 and client nonce 600.
    client.Service(20, [&](uint64_t, const void* data, int size) {
        CHECK(host.OnPacket(ids[1], data, static_cast<size_t>(size), 20,
                            [&](uint64_t, const void* rdata, int rsize) {
                                CHECK(client.OnPacket(ids[0], rdata, static_cast<size_t>(rsize), 20,
                                                      [&](uint64_t, const void*, int) {}));
                            }));
    });
    // Now send another report with the old client nonce and no current host nonce: must be ignored.
    int ignored_replies = 0;
    auto stale = MakeReport(1, 2, Roster::Stage::Pending, 2, 599, 499);
    // First count client nonce 600.
    client.Service(220, [&](uint64_t, const void* data, int size) {
        CHECK(host.OnPacket(ids[1], data, static_cast<size_t>(size), 220,
                            [&](uint64_t, const void* rdata, int rsize) {
                                CHECK(client.OnPacket(ids[0], rdata, static_cast<size_t>(rsize),
                                                      220, [&](uint64_t, const void*, int) {}));
                            }));
    });
    CHECK(host.stage() == Roster::Stage::Committed);
    CHECK(host.total() == 2);

    // Host ignores old client nonce without host nonce 500.
    CHECK(!host.OnPacket(ids[1], &stale, sizeof(stale), 250,
                         [&](uint64_t, const void*, int) { ++ignored_replies; }));
    CHECK(ignored_replies == 0);

    // Host keeps answering reports with the committed table after commit.
    int post_commit_replies = 0;
    auto late_valid = MakeReport(1, 2, Roster::Stage::Pending, 3, 600, 500);
    CHECK(host.OnPacket(ids[1], &late_valid, sizeof(late_valid), 300,
                        [&](uint64_t, const void* rdata, int rsize) {
                            Roster::Packet reply{};
                            std::memcpy(&reply, rdata, static_cast<size_t>(rsize));
                            CHECK(reply.stage == static_cast<uint8_t>(Roster::Stage::Committed));
                            CHECK(reply.counts[0] == 1 && reply.counts[1] == 1);
                            ++post_commit_replies;
                        }));
    CHECK(post_commit_replies == 1);
    CHECK(host.total() == 2);
}

static void TestCapAtFourAndHostNotZero() {
    // 3 machines, host at index 2, locals [2, 3, 2] -> table [2, 1, 1], total 4.
    auto ids = MakeIds(0x5000u);
    Roster::Agreement nodes[3];
    const int locals[3] = {2, 3, 2};
    for (int i = 0; i < 3; ++i)
        nodes[i].Reset(ids.data(), 3, i, 2, locals[i], 700u + static_cast<uint32_t>(i));

    CHECK(nodes[2].is_host());
    CHECK(!nodes[0].is_host());
    CHECK(nodes[2].Knows(ids[0]) && nodes[2].Knows(ids[1]) && !nodes[2].Knows(ids[2]));

    FakeNetwork net(42u);
    for (uint64_t now = 0; now <= 2000; now += 20) {
        net.DeliverDue(now, [&](uint64_t from, uint64_t to, const void* data, size_t size) {
            for (int i = 0; i < 3; ++i) {
                if (ids[i] == to) {
                    nodes[i].OnPacket(from, data, size, now,
                                      [&](uint64_t rto, const void* rdata, int rsize) {
                                          net.Send(now, ids[i], rto, rdata, rsize);
                                      });
                }
            }
        });
        for (int i = 0; i < 3; ++i) {
            nodes[i].Service(now, [&](uint64_t to, const void* data, int size) {
                net.Send(now, ids[i], to, data, size);
            });
        }
    }

    for (int i = 0; i < 3; ++i) {
        CHECK(nodes[i].stage() == Roster::Stage::Committed);
        CHECK(nodes[i].total() == 7);
        CHECK(nodes[i].GuestMask(ids[0]) == (1u << 3));
        CHECK(nodes[i].GuestMask(ids[1]) == ((1u << 4) | (1u << 5)));
        CHECK(nodes[i].GuestMask(ids[2]) == (1u << 6));
    }
    CHECK(nodes[0].locals() == 2 && nodes[0].Guest(1) == 3);
    CHECK(nodes[1].locals() == 3 && nodes[1].Guest(1) == 4 && nodes[1].Guest(2) == 5);
    CHECK(nodes[2].locals() == 2 && nodes[2].Guest(1) == 6);
}

static void TestEightPlayersOnFourMachines() {
    auto ids = MakeIds(0x5500u);
    Roster::Agreement nodes[4];
    for (int i = 0; i < 4; ++i)
        nodes[i].Reset(ids.data(), 4, i, 0, 2, 800u + static_cast<uint32_t>(i));

    FakeNetwork net(99u);
    for (uint64_t now = 0; now <= 2000; now += 20) {
        net.DeliverDue(now, [&](uint64_t from, uint64_t to, const void* data, size_t size) {
            for (int i = 0; i < 4; ++i) {
                if (ids[i] == to) {
                    nodes[i].OnPacket(from, data, size, now,
                                      [&](uint64_t rto, const void* rdata, int rsize) {
                                          net.Send(now, ids[i], rto, rdata, rsize);
                                      });
                }
            }
        });
        for (int i = 0; i < 4; ++i) {
            nodes[i].Service(now, [&](uint64_t to, const void* data, int size) {
                net.Send(now, ids[i], to, data, size);
            });
        }
        CheckConsistentUsable(nodes, 4, ids.data());
    }

    for (int i = 0; i < 4; ++i) {
        CHECK(nodes[i].stage() == Roster::Stage::Committed);
        CHECK(nodes[i].total() == 8);
        CHECK(nodes[i].locals() == 2);
        CHECK(nodes[i].Guest(1) == 4 + i);
        CHECK(nodes[i].GuestMask(ids[i]) == (1u << (4 + i)));
    }
}

static void TestFiveLocalsRejectedAndClamped() {
    auto ids = MakeIds(0x5600u);
    Roster::Agreement host, client;
    host.Reset(ids.data(), 2, 0, 0, 5, 901);
    client.Reset(ids.data(), 2, 1, 0, 5, 902);

    // Client claiming 5 locals on the wire is rejected.
    auto bad_rep = MakeReport(1, 2, Roster::Stage::Pending, 5, 902, 0);
    int replies = 0;
    CHECK(!host.OnPacket(ids[1], &bad_rep, sizeof(bad_rep), 0,
                         [&](uint64_t, const void*, int) { ++replies; }));
    CHECK(replies == 0);
    CHECK(!host.heard());

    // Client Reset() clamped 5 down to kMaxLocals (4).
    client.Service(0, [&](uint64_t, const void* data, int size) {
        Roster::Packet p{};
        std::memcpy(&p, data, static_cast<size_t>(size));
        CHECK(p.counts[1] == Roster::kMaxLocals);
        CHECK(host.OnPacket(ids[1], data, static_cast<size_t>(size), 0,
                            [&](uint64_t, const void* rdata, int rsize) {
                                CHECK(client.OnPacket(ids[0], rdata, static_cast<size_t>(rsize), 0,
                                                      [&](uint64_t, const void*, int) {}));
                            }));
    });
    for (uint64_t now : {uint64_t{200}, uint64_t{400}}) {
        client.Service(now, [&](uint64_t, const void* data, int size) {
            CHECK(host.OnPacket(ids[1], data, static_cast<size_t>(size), now,
                                [&](uint64_t, const void* rdata, int rsize) {
                                    CHECK(client.OnPacket(ids[0], rdata, static_cast<size_t>(rsize), now,
                                                          [&](uint64_t, const void*, int) {}));
                                }));
        });
    }
    CHECK(host.stage() == Roster::Stage::Committed);
    CHECK(host.total() == 8);
    CHECK(host.locals() == Roster::kMaxLocals);
    CHECK(client.locals() == Roster::kMaxLocals);
}

static void TestNeverReportsAndNoGuests() {
    auto ids = MakeIds(0x6000u);
    Roster::Agreement host, c1;
    host.Reset(ids.data(), 3, 0, 0, 2, 11);
    c1.Reset(ids.data(), 3, 1, 0, 1, 22);
    // Machine 2 never reports.

    for (uint64_t now = 0; now < 1000; now += 200) {
        c1.Service(now, [&](uint64_t, const void* data, int size) {
            host.OnPacket(ids[1], data, static_cast<size_t>(size), now,
                          [&](uint64_t, const void* rdata, int rsize) {
                              c1.OnPacket(ids[0], rdata, static_cast<size_t>(rsize), now,
                                          [&](uint64_t, const void*, int) {});
                          });
        });
    }
    CHECK(host.stage() == Roster::Stage::Pending);
    CHECK(host.heard());
    CHECK(host.guests_possible());
    CHECK(!host.Usable());
    CHECK(!c1.Usable());

    host.Settle();
    CHECK(host.stage() == Roster::Stage::Committed);
    CHECK(host.total() == 3);
    CHECK(host.locals() == 1);

    // No guests: client becomes Usable() even from a Proposed table with no guests.
    Roster::Agreement c_no_guest;
    c_no_guest.Reset(ids.data(), 2, 1, 0, 1, 99);
    const uint8_t one_each[2] = {1, 1};
    auto prop = MakeTable(0, 2, Roster::Stage::Proposed, one_each, 99, 88);
    CHECK(c_no_guest.OnPacket(ids[0], &prop, sizeof(prop), 0,
                              [&](uint64_t, const void*, int) {}));
    CHECK(c_no_guest.stage() == Roster::Stage::Proposed);
    CHECK(c_no_guest.Usable());
    CHECK(c_no_guest.total() == 2);
}

static void TestMalformedPackets() {
    auto ids = MakeIds(0x7000u);
    Roster::Agreement host, client;
    host.Reset(ids.data(), 2, 0, 0, 1, 101);
    client.Reset(ids.data(), 2, 1, 0, 1, 202);

    auto noop = [](uint64_t, const void*, int) {};
    auto good_rep = MakeReport(1, 2, Roster::Stage::Pending, 1, 202, 0);
    CHECK(Roster::Agreement::IsPacket(&good_rep, sizeof(good_rep)));
    CHECK(!Roster::Agreement::IsPacket(&good_rep, 2));
    CHECK(!Roster::Agreement::IsPacket(nullptr, sizeof(good_rep)));

    CHECK(!host.OnPacket(ids[1], nullptr, sizeof(good_rep), 0, noop));
    CHECK(!host.OnPacket(ids[1], &good_rep, sizeof(good_rep) - 1, 0, noop));
    CHECK(!host.OnPacket(ids[1], &good_rep, sizeof(good_rep) + 1, 0, noop));

    auto bad = good_rep;
    bad.magic ^= 1;
    CHECK(!Roster::Agreement::IsPacket(&bad, sizeof(bad)));
    CHECK(!host.OnPacket(ids[1], &bad, sizeof(bad), 0, noop));

    bad = good_rep;
    bad.version = Roster::kVersion + 1;
    CHECK(!host.OnPacket(ids[1], &bad, sizeof(bad), 0, noop));

    bad = good_rep;
    bad.kind = Roster::kKindTable;
    CHECK(!host.OnPacket(ids[1], &bad, sizeof(bad), 0, noop));

    bad = good_rep;
    bad.machines = 3;
    CHECK(!host.OnPacket(ids[1], &bad, sizeof(bad), 0, noop));

    bad = good_rep;
    bad.machine = 0; // self (host)
    CHECK(!host.OnPacket(ids[0], &bad, sizeof(bad), 0, noop));

    bad = good_rep;
    bad.machine = 2; // out of range
    CHECK(!host.OnPacket(ids[2], &bad, sizeof(bad), 0, noop));

    CHECK(!host.OnPacket(ids[2], &good_rep, sizeof(good_rep), 0, noop)); // wrong sender id

    bad = good_rep;
    bad.counts[1] = 0;
    CHECK(!host.OnPacket(ids[1], &bad, sizeof(bad), 0, noop));

    bad = good_rep;
    bad.counts[1] = 5;
    CHECK(!host.OnPacket(ids[1], &bad, sizeof(bad), 0, noop));

    bad = good_rep;
    bad.client_nonce = 0;
    CHECK(!host.OnPacket(ids[1], &bad, sizeof(bad), 0, noop));

    bad = good_rep;
    bad.stage = 3;
    CHECK(!host.OnPacket(ids[1], &bad, sizeof(bad), 0, noop));

    CHECK(!host.heard());

    // Client rejects malformed tables.
    const uint8_t ok_tbl[2] = {2, 1};
    auto good_tbl = MakeTable(0, 2, Roster::Stage::Proposed, ok_tbl, 202, 101);
    CHECK(!client.OnPacket(ids[2], &good_tbl, sizeof(good_tbl), 0, noop)); // not host id
    auto bad_tbl = good_tbl;
    bad_tbl.machine = 1;
    CHECK(!client.OnPacket(ids[0], &bad_tbl, sizeof(bad_tbl), 0, noop));
    bad_tbl = good_tbl;
    bad_tbl.client_nonce = 999;
    CHECK(!client.OnPacket(ids[0], &bad_tbl, sizeof(bad_tbl), 0, noop));
    bad_tbl = good_tbl;
    bad_tbl.host_nonce = 0;
    CHECK(!client.OnPacket(ids[0], &bad_tbl, sizeof(bad_tbl), 0, noop));
    bad_tbl = good_tbl;
    bad_tbl.counts[0] = 5; // > kMaxLocals
    bad_tbl.counts[1] = 4;
    CHECK(!client.OnPacket(ids[0], &bad_tbl, sizeof(bad_tbl), 0, noop));
    bad_tbl = good_tbl;
    bad_tbl.counts[0] = 0;
    CHECK(!client.OnPacket(ids[0], &bad_tbl, sizeof(bad_tbl), 0, noop));
    CHECK(!client.heard());

    client.Clear();
    CHECK(client.machines() == 0);
    CHECK(!client.Usable());
    CHECK(!client.Knows(ids[0]));
}

static void TestReportLimitAndImmediateConfirm() {
    auto ids = MakeIds(0x8000u);
    Roster::Agreement client;
    client.Reset(ids.data(), 2, 1, 0, 1, 303);

    int sent = 0;
    for (uint64_t now = 0; now < 20000; now += Roster::kReportMs) {
        client.Service(now, [&](uint64_t to, const void*, int) {
            CHECK(to == ids[0]);
            ++sent;
        });
    }
    CHECK(sent == Roster::kMaxUnanswered);

    // Once answered, client continues every 200 ms and answers a new Proposed table at once.
    auto pending = MakeTable(0, 2, Roster::Stage::Pending, nullptr, 303, 404);
    CHECK(client.OnPacket(ids[0], &pending, sizeof(pending), 20000,
                          [&](uint64_t, const void*, int) {}));
    CHECK(client.heard());

    int after_answer = 0;
    client.Service(20000, [&](uint64_t, const void*, int) { ++after_answer; });
    CHECK(after_answer == 1);
    client.Service(20050, [&](uint64_t, const void*, int) { ++after_answer; });
    CHECK(after_answer == 1);

    const uint8_t tbl[2] = {2, 1};
    auto prop = MakeTable(0, 2, Roster::Stage::Proposed, tbl, 303, 404);
    CHECK(client.OnPacket(ids[0], &prop, sizeof(prop), 20060,
                          [&](uint64_t, const void*, int) {}));
    client.Service(20060, [&](uint64_t, const void* data, int size) {
        Roster::Packet p{};
        std::memcpy(&p, data, static_cast<size_t>(size));
        CHECK(p.stage == static_cast<uint8_t>(Roster::Stage::Proposed));
        CHECK(p.counts[0] == 2 && p.counts[1] == 1);
        ++after_answer;
    });
    CHECK(after_answer == 2);
}

// Every machine creates its players at some moment, as online.cpp does it, and packets go on arriving afterwards.
// What counts is the table each one created its players with, and that nothing changes it later.
static void TestCreationDecisions() {
    std::mt19937 master(42u);
    int with_guests = 0, left = 0, never_heard = 0;
    for (int trial = 0; trial < 3000; ++trial) {
        const int machines = 2 + trial % 3;
        auto ids = MakeIds(0x9000u);
        Roster::Agreement nodes[4];
        int locals[4]{}, total[4]{};
        bool created[4]{}, leaves[4]{};
        uint64_t create_at[4]{};
        for (int i = 0; i < machines; ++i) {
            locals[i] = 1 + static_cast<int>(master() % 2);
            nodes[i].Reset(ids.data(), machines, i, 0, locals[i], 1000u + static_cast<uint32_t>(i));
            create_at[i] = master() % 4000;
        }
        FakeNetwork net(master());
        net.drop_prob = (trial % 4) * 0.3;
        net.min_delay = 20;
        net.max_delay = (trial % 5 == 0) ? 3000 : 200;

        for (uint64_t now = 0; now <= 24000; now += 20) {
            net.DeliverDue(now, [&](uint64_t from, uint64_t to, const void* data, size_t size) {
                for (int i = 0; i < machines; ++i) {
                    if (ids[i] == to)
                        nodes[i].OnPacket(from, data, size, now, [&](uint64_t rto, const void* rdata, int rsize) {
                            net.Send(now, ids[i], rto, rdata, rsize);
                        });
                }
            });
            for (int i = 0; i < machines; ++i) {
                auto& n = nodes[i];
                n.Service(now, [&](uint64_t to, const void* data, int size) { net.Send(now, ids[i], to, data, size); });
                if (created[i]) {
                    CHECK(leaves[i] || n.total() == total[i]);
                    continue;
                }
                if (now < create_at[i])
                    continue;
                const uint64_t waited = now - create_at[i];
                if (i == 0) {
                    if (!n.Usable() && (n.guests_possible() || n.heard()) && waited < 5000)
                        continue;
                    n.Settle();
                } else if (!n.Usable()) {
                    if (n.heard() && waited < 15000)
                        continue;
                    leaves[i] = n.heard();
                    never_heard += !n.heard();
                    n.Decline();
                }
                created[i] = true;
                total[i] = n.total();
            }
        }
        // A client without a table plays with one player per machine.
        for (int i = 0; i < machines; ++i) {
            CHECK(created[i]);
            left += leaves[i];
            if (!leaves[i])
                CHECK((total[i] ? total[i] : machines) == total[0]);
        }
        with_guests += total[0] > machines;
    }
    CHECK(with_guests > 100 && left > 0 && never_heard > 0); // the runs reach every outcome
}

int main() {
    TestCreationDecisions();
    TestLossySimulation();
    TestConfirmationsDroppedThenSettle();
    TestSettleWhileProposedInFlight();
    TestPreviousLoadPackets();
    TestCapAtFourAndHostNotZero();
    TestEightPlayersOnFourMachines();
    TestFiveLocalsRejectedAndClamped();
    TestNeverReportsAndNoGuests();
    TestMalformedPackets();
    TestReportLimitAndImmediateConfirm();
    std::printf("roster: all checks passed\n");
    return 0;
}
