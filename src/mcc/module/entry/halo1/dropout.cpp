// Halo CE co-op dropout: what the simulation does about players whose machine is gone. Runs in the lockstep
// simulation from hot join's hooks and decides from Online::Gone() and simulation state alone, so every machine
// does the same on the same tick.
#include "halo1.h"

#include "global/Global.h"

namespace Halo1::Entry::Dropout {
    // Separate gate (no hooks of its own): a missing offset leaves dropout off without touching hot join.
    ::AlphaRing::Feature dropout_feature{"Halo CE co-op dropout",
                                         {OFFSET_HALO1_PV_PLAYERS, OFFSET_HALO1_PV_GAME_ENGINE,
                                          OFFSET_HALO1_PF_PLAYER_SET_UNIT, OFFSET_HALO1_PF_OBJECT_DELETE,
                                          OFFSET_HALO1_PF_OBJECT_TRY_AND_GET, OFFSET_HALO1_PV_RESPAWN_WAITING,
                                          OFFSET_HALO1_PV_RESPAWN_TICKS}};

    constexpr int kPlayers = 4;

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
}
