#include "mcc/online/RespawnChoice.h"

#include <cstdio>
#include <cstdlib>

#define CHECK(expr)                                                                 \
    do {                                                                            \
        if (!(expr)) {                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);    \
            std::exit(1);                                                           \
        }                                                                           \
    } while (0)

namespace Choice = MCC::Online::RespawnChoice;

static void TestEmpty() {
    CHECK(Choice::Pick(nullptr, 0, false) == -1);
    CHECK(Choice::Pick(nullptr, 0, true) == -1);
    Choice::Mate m{0, 0, 0, true, true};
    CHECK(Choice::Pick(&m, 0, false) == -1);
}

static void TestOneSafe() {
    Choice::Mate m{10, 20, 30, true, true};
    CHECK(Choice::Pick(&m, 1, false) == 0);
    CHECK(Choice::Pick(&m, 1, true) == 0);
}

static void TestStragglerLosesToUnsafeGroup() {
    Choice::Mate mates[] = {
        {100, 0, 0, true, true},   // lone safe straggler
        {0, 0, 0, true, false},    // unsafe group of 3
        {5, 0, 0, true, false},
        {10, 0, 0, true, false},
    };
    CHECK(Choice::Pick(mates, 4, false) == -1);
    CHECK(Choice::Pick(mates, 4, true) == 1);
}

static void TestAirborneCountForGroupNotPicked() {
    Choice::Mate mates[] = {
        {100, 0, 0, true, true},   // safe straggler
        {0, 0, 0, false, true},    // airborne group of 3 pulls the anchor here
        {2, 0, 0, false, true},
        {4, 0, 0, true, false},    // grounded but unsafe member of the group
    };
    CHECK(Choice::Pick(mates, 4, false) == -1);
    CHECK(Choice::Pick(mates, 4, true) == 3);
}

static void TestNobodyGrounded() {
    Choice::Mate mates[] = {
        {0, 0, 0, false, true},
        {1, 0, 0, false, true},
    };
    CHECK(Choice::Pick(mates, 2, false) == -1);
    CHECK(Choice::Pick(mates, 2, true) == -1);
}

static void TestTiesGoToFirst() {
    // Two separate pairs tie for anchor (first pair wins); inside it, first grounded safe wins.
    Choice::Mate mates[] = {
        {0, 0, 0, true, true},
        {5, 0, 0, true, true},
        {100, 0, 0, true, true},
        {105, 0, 0, true, true},
    };
    CHECK(Choice::Pick(mates, 4, false) == 0);
}

static void TestAirborneGroupFallsBackOutsideWhenWaited() {
    Choice::Mate mates[] = {
        {0, 0, 0, false, true},    // airborne pair is the anchor group
        {1, 0, 0, false, true},
        {100, 0, 0, true, false},  // grounded outside the group
    };
    CHECK(Choice::Pick(mates, 3, false) == -1);
    CHECK(Choice::Pick(mates, 3, true) == 2);
}

int main() {
    TestEmpty();
    TestOneSafe();
    TestStragglerLosesToUnsafeGroup();
    TestAirborneCountForGroupNotPicked();
    TestNobodyGrounded();
    TestTiesGoToFirst();
    TestAirborneGroupFallsBackOutsideWhenWaited();
    std::printf("respawn choice: all checks passed\n");
    return 0;
}
