// Halo CE co-op dropout: what the simulation does about players whose machine is gone, and scripts that wait for a
// second living player after one leaves. Runs in the lockstep simulation and decides from Online::Gone() and
// simulation state alone, so every machine does the same on the same tick.
#include "halo1.h"

#include "global/Global.h"

#include <cstring>

namespace Halo1::Entry::Dropout {
    // Separate gate (no hooks of its own): a missing offset leaves dropout off without touching hot join.
    ::AlphaRing::Feature dropout_feature{"Halo CE co-op dropout",
                                         {OFFSET_HALO1_PV_PLAYERS, OFFSET_HALO1_PV_GAME_ENGINE,
                                          OFFSET_HALO1_PF_PLAYER_SET_UNIT, OFFSET_HALO1_PF_OBJECT_DELETE,
                                          OFFSET_HALO1_PF_OBJECT_TRY_AND_GET, OFFSET_HALO1_PV_RESPAWN_WAITING,
                                          OFFSET_HALO1_PV_RESPAWN_TICKS}};

    constexpr int kPlayers = 16;

    bool Campaign(__int64 module) { return *(void**)(module + OFFSET_HALO1_PV_GAME_ENGINE) == nullptr; }

    // The player's record in the players data array, null while it isn't in use.
    char* Record(__int64 module, int index) {
        char* players = *(char**)(module + OFFSET_HALO1_PV_PLAYERS);
        if (players == nullptr || index < 0 || index >= kPlayers) return nullptr;
        char* record = players + *(int*)(players + 0x34) + 0xC20 * index;
        return *(short*)record != 0 ? record : nullptr;
    }

    int Unit(__int64 module, int index) {
        char* record = Record(module, index);
        return record ? *(int*)(record + 0x64) : -1;
    }

    void Before(__int64 module) {
        uint32_t gone = Online::Gone();
        if (gone == 0 || !module || !dropout_feature.Available() || !Campaign(module)) return;

        bool any_present = false;
        for (int i = 0; i < kPlayers; ++i)
            if ((gone & (1u << i)) == 0 && Unit(module, i) != -1) any_present = true;

        for (int i = 0; i < kPlayers; ++i) {
            if ((gone & (1u << i)) == 0) continue;
            char* record = Record(module, i);
            int unit = record ? *(int*)(record + 0x64) : -1;
            if (unit == -1) continue;
            if (any_present) {
                int player = *(unsigned short*)record << 16 | i;
                ((void (*)(int, int))(module + OFFSET_HALO1_PF_PLAYER_SET_UNIT))(player, -1);
                ((void (*)(int))(module + OFFSET_HALO1_PF_OBJECT_DELETE))(unit);
                LOG_INFO("[DO] player {} left", i);
            } else {
                // Same bit as unit_kill: lets the game's own "everybody is dead" reload the checkpoint.
                char* data = ((char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET))(unit, 3);
                if (data != nullptr) *(unsigned short*)(data + 194) |= 0x20;
            }
        }
    }

    void After(__int64 module) {
        uint32_t gone = Online::Gone();
        if (gone == 0 || !module || !dropout_feature.Available() || !Campaign(module)) return;
        for (int i = 0; i < kPlayers; ++i) {
            if ((gone & (1u << i)) != 0 || Record(module, i) == nullptr) continue;
            if (Unit(module, i) == -1) return;
        }
        // Nobody is waiting to respawn; otherwise the living are told so and the next death skips its delay.
        *(unsigned char*)(module + OFFSET_HALO1_PV_RESPAWN_WAITING) = 0;
        *(short*)(module + OFFSET_HALO1_PV_RESPAWN_TICKS) = 0;
    }

    bool Holds(int player) {
        int index = player & 0xFFFF;
        return index >= 0 && index < kPlayers && (Online::Gone() & (1u << index)) != 0;
    }

    EntryFeature("Halo CE scripts that wait for a lost player",
                 OFFSET_HALO1_PF_VEHICLE_TEST_SEAT_LIST,
                 OFFSET_HALO1_PF_UNIT_HEALTH,
                 OFFSET_HALO1_PV_PLAYERS,
                 OFFSET_HALO1_PV_GAME_ENGINE,
                 OFFSET_HALO1_PF_OBJECT_LIST_FIRST,
                 OFFSET_HALO1_PF_OBJECT_LIST_NEXT,
                 OFFSET_HALO1_PV_SCENARIO,
                 OFFSET_HALO1_PV_TAG_DATA,
                 OFFSET_HALO1_PV_TAG_DATA_ADDRESS,
                 OFFSET_HALO1_PV_GAME_TIME);

    int Tick(__int64 module) {
        char* time = *(char**)(module + OFFSET_HALO1_PV_GAME_TIME);
        return time ? *(int*)(time + 12) : -1;
    }

    // The unit of the only player left after a dropout, else -1. (players) lists just those with a unit, so two who are
    // left still satisfy a script that waits for a second one.
    int LastUnit(__int64 module) {
        uint32_t gone = Online::Gone();
        if (gone == 0 || !module || !Campaign(module)) return -1;
        int unit = -1;
        int left = 0;
        for (int i = 0; i < kPlayers; ++i) {
            if ((gone & (1u << i)) != 0 || Record(module, i) == nullptr) continue;
            ++left;
            unit = Unit(module, i);
        }
        return left == 1 ? unit : -1;
    }

    bool OnlyObject(__int64 module, int list, int target) {
        if (list == -1) return false;
        int iterator = 0;
        int first = ((int (*)(unsigned short, int*))(module + OFFSET_HALO1_PF_OBJECT_LIST_FIRST))((unsigned short)list,
                                                                                                    &iterator);
        if (first != target) return false;
        return ((int (*)(__int64, int*))(module + OFFSET_HALO1_PF_OBJECT_LIST_NEXT))(0, &iterator) == -1;
    }

    // The Silent Cartographer ends once players sit in both front seats of the Pelican.
    Halo1Entry(entry_vehicle_test_seat_list, OFFSET_HALO1_PF_VEHICLE_TEST_SEAT_LIST, char, vehicle_test_seat_list,
               int vehicle, const char* seat, int list) {
        auto original = (char (*)(int, const char*, int))entry_vehicle_test_seat_list.m_pOriginal;
        char result = original(vehicle, seat, list);
        if (result != 0 || seat == nullptr) return result;
        __int64 module = entry_vehicle_test_seat_list.m_target - entry_vehicle_test_seat_list.m_offset;
        int last = LastUnit(module);
        if (last == -1) return result;
        const char* other = nullptr;
        if (_stricmp(seat, "p-riderlf") == 0)
            other = "p-riderrf";
        else if (_stricmp(seat, "p-riderrf") == 0)
            other = "p-riderlf";
        if (other == nullptr || !OnlyObject(module, list, last)) return result;
        result = original(vehicle, other, list);
        if (result != 0) {
            static int logged = -1000;
            int tick = Tick(module);
            if (tick < logged || tick - logged >= 150) {
                logged = tick;
                LOG_INFO("[DO] seat test: one player left");
            }
        }
        return result;
    }

    bool HasScript(__int64 module, const char* name) {
        char* scenario = *(char**)(module + OFFSET_HALO1_PV_SCENARIO);
        if (scenario == nullptr) return false;
        char* scripts = Regroup::TagBlock(module, *(int*)(scenario + 0x4A0));
        if (scripts == nullptr) return false;
        for (int i = 0; i < *(int*)(scenario + 0x49C); ++i)
            if (_stricmp(scripts + 92 * i, name) == 0) return true;
        return false;
    }

    // Only the script function unit_get_health calls this. Cursed Halo's last level (its `main_wave`) starts the next
    // wave once (player0) and (player1) are both alive, and tests nobody else's health; (player1) is none here.
    Halo1Entry(entry_unit_health, OFFSET_HALO1_PF_UNIT_HEALTH, float, unit_health, int unit) {
        __int64 module = entry_unit_health.m_target - entry_unit_health.m_offset;
        if (unit == -1 && LastUnit(module) != -1 && HasScript(module, "main_wave")) {
            static int logged = -1000;
            int tick = Tick(module);
            if (tick < logged || tick - logged >= 150) {
                logged = tick;
                LOG_INFO("[DO] health test: one player left");
            }
            return 1.0f;
        }
        return ((unit_health_t)entry_unit_health.m_pOriginal)(unit);
    }
}
