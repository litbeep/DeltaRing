#include "../src/mcc/online/CoopSave.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#define CHECK(expr)                                                                 \
    do {                                                                            \
        if (!(expr)) {                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);    \
            std::exit(1);                                                           \
        }                                                                           \
    } while (0)

namespace CS = MCC::Online::CoopSave;

static CS::Head MakeGoodHead(uint8_t machines = 2, uint8_t players = 2, uint64_t saved_at = 1000) {
    CS::Head h{};
    std::memcpy(h.magic, CS::kMagic, sizeof(CS::kMagic));
    h.version = CS::kVersion;
    h.head_size = sizeof(CS::Head);
    for (int i = 0; i < 16; ++i) {
        h.campaign[i] = static_cast<uint8_t>(i + 1);
        h.map[i] = static_cast<uint8_t>(0xA0 + i);
    }
    h.skulls = 0x1234ULL;
    h.options56 = 1;
    h.options64 = 2;
    h.difficulty = 2;
    h.machines = machines;
    h.players = players;
    h.tick = 420;
    h.seed = 0xCAFEBABEu;
    h.searches = 19;
    h.state_size = 6029312;
    h.raw_size = 6029312 + 128;
    h.packed_size = 200000;
    h.saved_at = saved_at;
    h.raw_hash = 0x1122334455667788ULL;
    h.head_hash = CS::HashHead(h);
    return h;
}

static void TestValidHead() {
    const CS::Head good = MakeGoodHead();
    const uint64_t good_size = sizeof(CS::Head) + good.packed_size;
    CHECK(CS::ValidHead(good, good_size));
    const CS::Head eight = MakeGoodHead(4, 8);
    CHECK(CS::ValidHead(eight, sizeof(CS::Head) + eight.packed_size));

    // Wrong file size.
    CHECK(!CS::ValidHead(good, good_size - 1));
    CHECK(!CS::ValidHead(good, good_size + 1));

    // Each broken field (re-hashed so the field check itself is tested).
    auto check_bad = [&](auto fn) {
        CS::Head bad = MakeGoodHead();
        fn(bad);
        bad.head_hash = CS::HashHead(bad);
        CHECK(!CS::ValidHead(bad, sizeof(CS::Head) + bad.packed_size));
    };

    check_bad([](CS::Head& h) { h.magic[0] = 'X'; });
    check_bad([](CS::Head& h) { h.version = CS::kVersion + 1; });
    check_bad([](CS::Head& h) { h.head_size = sizeof(CS::Head) - 4; });
    check_bad([](CS::Head& h) { h.packed_size = 0; });
    check_bad([](CS::Head& h) { h.packed_size = static_cast<uint32_t>(CS::kMaxPacked + 1); });
    check_bad([](CS::Head& h) { h.state_size = 0; });
    check_bad([](CS::Head& h) { h.state_size = h.raw_size + 1; });
    check_bad([](CS::Head& h) { h.raw_size = static_cast<uint32_t>(CS::kMaxRaw + 1); });
    check_bad([](CS::Head& h) { h.players = 1; });
    check_bad([](CS::Head& h) { h.players = MCC::Online::Roster::kMaxPlayers + 1; });
    check_bad([](CS::Head& h) { h.machines = 1; });
    check_bad([](CS::Head& h) { h.machines = MCC::Online::Roster::kMaxMachines + 1; });
    check_bad([](CS::Head& h) { h.machines = 3; h.players = 2; });

    // One flipped bit anywhere before head_hash.
    for (size_t byte = 0; byte < offsetof(CS::Head, head_hash); ++byte) {
        for (int bit = 0; bit < 8; ++bit) {
            CS::Head flipped = good;
            reinterpret_cast<uint8_t*>(&flipped)[byte] ^= static_cast<uint8_t>(1u << bit);
            CHECK(!CS::ValidHead(flipped, good_size));
        }
    }
}

static void TestPick() {
    CHECK(CS::Pick(nullptr, 0, 2, 2) == -1);
    CS::Head empty[1]{};
    CHECK(CS::Pick(empty, 0, 2, 2) == -1);

    // Too few players.
    CS::Head too_small[2] = {MakeGoodHead(2, 2, 100), MakeGoodHead(2, 2, 200)};
    CHECK(CS::Pick(too_small, 2, 2, 3) == -1);

    // Newest with equal machine count beats a newer one with another machine count.
    CS::Head mixed[3] = {
        MakeGoodHead(2, 2, 100),
        MakeGoodHead(2, 3, 200),
        MakeGoodHead(3, 3, 500),
    };
    CHECK(CS::Pick(mixed, 3, 2, 2) == 1);

    // No equal machine count takes the newest with players >= min_players.
    CS::Head fallback[3] = {
        MakeGoodHead(2, 2, 100),
        MakeGoodHead(3, 3, 300),
        MakeGoodHead(4, 4, 250),
    };
    CHECK(CS::Pick(fallback, 3, 2, 3) == 1);
}

static void TestFileName() {
    uint8_t c1[16]{};
    uint8_t c2[16]{};
    c1[0] = 0xAB;
    c1[15] = 0x0F;
    c2[0] = 0xAC;
    c2[15] = 0x0F;

    std::string n1 = CS::FileName(c1, 2);
    std::string n2 = CS::FileName(c1, 3);
    std::string n3 = CS::FileName(c2, 2);

    CHECK(n1 == "alpha_ring_coop_halo1_ab00000000000000000000000000000f_2p.sav");
    CHECK(n1 != n2);
    CHECK(n1 != n3);
    CHECK(n2 != n3);
}

int main() {
    TestValidHead();
    TestPick();
    TestFileName();
    std::puts("coop_save_test: PASS");
    return 0;
}
