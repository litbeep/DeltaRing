// Halo CE reverse pistol (Cursed Halo): the map's continuous script `reverse_pistol_update` calls
// player0_look_invert_pitch on every machine while player0 or player1 holds weapons\reverse\reverse, and the engine
// saves that flag to the profile. Suppress that write from the script and instead invert only the local input whose
// unit actually has the weapon readied, by flipping the fresh look-inversion byte after input_preferences reads it.
#include "halo1.h"

#include "global/Global.h"

#include <atomic>
#include <cstring>

namespace Halo1::Entry::ReversePistol {
    EntryFeature("Halo CE reverse pistol", OFFSET_HALO1_PF_INPUT_PREFERENCES, OFFSET_HALO1_PF_SCRIPT_LOOK_INVERT,
                 OFFSET_HALO1_PF_LOOK_INVERT_SET, OFFSET_HALO1_PV_INPUT_PREFERENCES, OFFSET_HALO1_PV_LOCAL_PLAYERS,
                 OFFSET_HALO1_PF_OBJECT_TRY_AND_GET, OFFSET_HALO1_PF_TAG_GET_NAME, OFFSET_HALO1_PF_LOCAL_PLAYER_INPUT,
                 OFFSET_HALO1_PV_HS_THREADS, OFFSET_HALO1_PV_SCENARIO, OFFSET_HALO1_PV_TAG_DATA,
                 OFFSET_HALO1_PV_TAG_DATA_ADDRESS);

    std::atomic<unsigned> s_inverted = 0; // bit per local input 0..3
    thread_local bool t_suppress_look_invert = false;

    void Update(__int64 module) {
        if (!entry_feature->Available()) return;
        char* globals = *(char**)(module + OFFSET_HALO1_PV_LOCAL_PLAYERS);
        if (globals == nullptr) return;
        auto get = (char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET);
        auto tag_name = (const char* (*)(int))(module + OFFSET_HALO1_PF_TAG_GET_NAME);
        auto input_of = (int (*)(int))(module + OFFSET_HALO1_PF_LOCAL_PLAYER_INPUT);
        unsigned mask = 0;
        for (int slot = 0; slot < 4; ++slot) {
            int unit = *(int*)(globals + 0xC8 + 4 * slot);
            if (unit == -1) continue;
            char* data = get(unit, 3);
            if (data == nullptr) continue;
            int weapon_slot = *(signed char*)(data + 723);
            if (weapon_slot < 0 || weapon_slot >= 4) continue;
            int weapon = *(int*)(data + 728 + 4 * weapon_slot);
            if (weapon == -1) continue;
            char* weapon_data = get(weapon, 4);
            if (weapon_data == nullptr) continue;
            const char* name = tag_name(*(int*)weapon_data);
            if (name == nullptr || _stricmp(name, "weapons\\reverse\\reverse") != 0) continue;
            int input = input_of(slot);
            if (input >= 0 && input < 4) mask |= 1u << input;
        }
        unsigned before = s_inverted.exchange(mask);
        if (before != mask) LOG_INFO("[RP] inverted inputs {:x}", mask);
    }

    void Reset() { s_inverted = 0; }

    const char* ScriptName(__int64 module, unsigned thread) {
        char* threads = *(char**)(module + OFFSET_HALO1_PV_HS_THREADS);
        if (threads == nullptr) return nullptr;
        char* record = threads + *(int*)(threads + 52) + 1300 * (thread & 0xFFFF);
        if (*(unsigned char*)(record + 2) != 0) return nullptr;
        short index = *(short*)(record + 4);
        char* scenario = *(char**)(module + OFFSET_HALO1_PV_SCENARIO);
        if (scenario == nullptr || index < 0 || index >= *(int*)(scenario + 0x49C)) return nullptr;
        char* scripts = Regroup::TagBlock(module, *(int*)(scenario + 0x4A0));
        return scripts ? scripts + 92 * index : nullptr;
    }

    Halo1Entry(entry_input_preferences, OFFSET_HALO1_PF_INPUT_PREFERENCES, __int64, input_preferences, int input) {
        __int64 result = ((input_preferences_t)entry_input_preferences.m_pOriginal)(input);
        if (input >= 0 && input < 4 && (s_inverted.load() & (1u << input)) != 0) {
            __int64 module = entry_input_preferences.m_target - entry_input_preferences.m_offset;
            char* prefs = (char*)(module + OFFSET_HALO1_PV_INPUT_PREFERENCES) + 0x8A0 * input;
            prefs[0x896] = prefs[0x896] == 0 ? 1 : 0; // original writes it fresh each frame
        }
        return result;
    }

    Halo1Entry(entry_script_look_invert, OFFSET_HALO1_PF_SCRIPT_LOOK_INVERT, void*, script_look_invert,
               short function, unsigned thread, char first, __int64 a4) {
        __int64 module = entry_script_look_invert.m_target - entry_script_look_invert.m_offset;
        const char* name = ScriptName(module, thread);
        bool before = t_suppress_look_invert;
        t_suppress_look_invert =
            name != nullptr && _stricmp(name, "reverse_pistol_update") == 0 && HotJoin::Available();
        void* result = ((script_look_invert_t)entry_script_look_invert.m_pOriginal)(function, thread, first, a4);
        t_suppress_look_invert = before;
        return result;
    }

    Halo1Entry(entry_look_invert_set, OFFSET_HALO1_PF_LOOK_INVERT_SET, __int64, look_invert_set, char on) {
        if (t_suppress_look_invert) return 0; // neither changed nor saved; a10's look tutorial still gets through
        return ((look_invert_set_t)entry_look_invert_set.m_pOriginal)(on);
    }
}
