// Halo CE script hazards with 3-4 players: maps test (player1) - the anchor - against a trigger volume and then call
// damage_object on it, or scale / change max vitality on it alone. Extend those tests and effects to the extras from
// Regroup, using only simulation state so every machine agrees on every tick. With fewer than three bodies nothing
// changes.
#include "halo1.h"

#include "global/Global.h"

#include <cstring>

namespace Halo1::Entry::Hazards {
    EntryFeature("Halo CE script hazards with 3-4 players", OFFSET_HALO1_PF_SCRIPT_TEST_VOLUME_OBJECT,
                 OFFSET_HALO1_PF_OBJECT_IN_TRIGGER, OFFSET_HALO1_PF_OBJECTS_IN_TRIGGER,
                 OFFSET_HALO1_PF_OBJECT_LIST_FIRST, OFFSET_HALO1_PF_OBJECT_LIST_NEXT,
                 OFFSET_HALO1_PF_SCRIPT_DAMAGE_OBJECT, OFFSET_HALO1_PF_SCRIPT_SET_SCALE,
                 OFFSET_HALO1_PF_SCRIPT_MAX_VITALITY, OFFSET_HALO1_PV_GAME_TIME, OFFSET_HALO1_PV_PLAYERS,
                 OFFSET_HALO1_PV_GAME_ENGINE, OFFSET_HALO1_PV_SCENARIO, OFFSET_HALO1_PV_TAG_DATA,
                 OFFSET_HALO1_PV_TAG_DATA_ADDRESS, OFFSET_HALO1_PF_TAG_GET, OFFSET_HALO1_PF_OBJECT_TRY_AND_GET);

    // What the last test of the anchor alone found; the script hurts them in the same tick or not at all.

    struct Remembered {
        int tick = -1;
        int anchor = -1;
        bool anchor_in = false;
        int count = 0;
        int unit[Regroup::kPlayers - 2] = {};
        bool inside[Regroup::kPlayers - 2] = {};
    };

    thread_local bool t_in_script_test = false;
    thread_local bool t_in_objects_test = false;
    thread_local Remembered t_last;

    int Tick(__int64 module) {
        char* time = *(char**)(module + OFFSET_HALO1_PV_GAME_TIME);
        return time ? *(int*)(time + 12) : -1;
    }

    // Water and lava are handled for everybody by regroup.cpp's Update.
    bool IgnoredVolume(__int64 module, short volume) {
        const char* name = Regroup::VolumeName(module, volume);
        return name != nullptr && (_stricmp(name, "water") == 0 || _stricmp(name, "lava") == 0);
    }

    bool OnlyObject(__int64 module, int list, int target) {
        if (list == -1) return false;
        int iterator = 0;
        int first = ((int (*)(unsigned short, int*))(module + OFFSET_HALO1_PF_OBJECT_LIST_FIRST))((unsigned short)list,
                                                                                                    &iterator);
        if (first != target) return false;
        return ((int (*)(__int64, int*))(module + OFFSET_HALO1_PF_OBJECT_LIST_NEXT))(0, &iterator) == -1;
    }

    Halo1Entry(entry_script_test_volume, OFFSET_HALO1_PF_SCRIPT_TEST_VOLUME_OBJECT, unsigned short*,
               script_test_volume_object, short function, unsigned thread, char first, __int64 a4) {
        bool before = t_in_script_test;
        t_in_script_test = true;
        unsigned short* result =
            ((unsigned short* (*)(short, unsigned, char, __int64))entry_script_test_volume.m_pOriginal)(
                function, thread, first, a4);
        t_in_script_test = before;
        return result;
    }

    char TestParty(__int64 module, short volume, const Regroup::Party& party, char anchor_in);

    Halo1Entry(entry_object_in_trigger, OFFSET_HALO1_PF_OBJECT_IN_TRIGGER, char, object_in_trigger, short volume,
               int object) {
        auto original = (char (*)(short, int))entry_object_in_trigger.m_pOriginal;
        __int64 module = entry_object_in_trigger.m_target - entry_object_in_trigger.m_offset;
        char result = original(volume, object);
        if (!t_in_script_test || t_in_objects_test) return result;
        bool race = false;
        if (Race::Test(module, volume, object, &race)) return race ? 1 : 0;
        Regroup::Party party = Regroup::Extras(module);
        if (party.count == 0 || object != party.anchor) return result;
        if (IgnoredVolume(module, volume)) return result;
        return TestParty(module, volume, party, result);
    }

    char TestParty(__int64 module, short volume, const Regroup::Party& party, char anchor_in) {
        auto original = (char (*)(short, int))entry_object_in_trigger.m_pOriginal;
        Remembered state;
        state.tick = Tick(module);
        state.anchor = party.anchor;
        state.anchor_in = anchor_in != 0;
        state.count = party.count;
        bool extra_in = false;
        for (int k = 0; k < party.count; ++k) {
            state.unit[k] = party.unit[k];
            state.inside[k] = original(volume, party.unit[k]) != 0;
            extra_in = extra_in || state.inside[k];
        }
        bool any = state.anchor_in || extra_in;
        t_last = any ? state : Remembered{};
        return any ? 1 : 0;
    }

    Halo1Entry(entry_objects_in_trigger, OFFSET_HALO1_PF_OBJECTS_IN_TRIGGER, char, objects_in_trigger,
               unsigned short volume, int list, char all) {
        auto original = (char (*)(unsigned short, int, char))entry_objects_in_trigger.m_pOriginal;
        __int64 module = entry_objects_in_trigger.m_target - entry_objects_in_trigger.m_offset;
        Regroup::Party party = Regroup::Extras(module);
        bool before = t_in_objects_test;
        t_in_objects_test = true;
        char result = original(volume, list, all);
        t_in_objects_test = before;
        if (all != 0) return Crowd::Gate::Test(module, (short)volume, list, result);
        if (party.count == 0 || IgnoredVolume(module, (short)volume)) return result;
        if (!OnlyObject(module, list, party.anchor)) return result;
        return TestParty(module, (short)volume, party, result);
    }

    Halo1Entry(entry_damage_object, OFFSET_HALO1_PF_SCRIPT_DAMAGE_OBJECT, __int64, script_damage_object, int effect,
               int object) {
        auto original = (__int64 (*)(int, int))entry_damage_object.m_pOriginal;
        __int64 module = entry_damage_object.m_target - entry_damage_object.m_offset;
        Regroup::Party party = Regroup::Extras(module);
        if (party.count == 0 || object != party.anchor) return original(effect, object);
        int tick = Tick(module);
        if (t_last.tick == tick && t_last.anchor == party.anchor) {
            Remembered state = t_last;
            t_last = {};
            __int64 result = state.anchor_in ? original(effect, object) : 0;
            int hit = 0;
            for (int k = 0; k < state.count; ++k) {
                if (!state.inside[k]) continue;
                original(effect, state.unit[k]);
                ++hit;
            }
            static int logged = -1000; // heat and the like hurt every tick
            if (hit > 0 && (tick < logged || tick - logged >= 150)) {
                logged = tick;
                LOG_INFO("[HZ] damage effect {:x} reached {} extra(s) in its volume", effect, hit);
            }
            return result;
        }
        // No volume test of its own (e.g. generators): hit the anchor and every extra.
        __int64 result = original(effect, object);
        for (int k = 0; k < party.count; ++k) original(effect, party.unit[k]);
        LOG_INFO("[HZ] damage effect {:x} reached {} extra(s)", effect, party.count);
        return result;
    }

    Halo1Entry(entry_set_scale, OFFSET_HALO1_PF_SCRIPT_SET_SCALE, void, script_set_scale, int object, float scale,
               short ticks) {
        auto original = (void (*)(int, float, short))entry_set_scale.m_pOriginal;
        __int64 module = entry_set_scale.m_target - entry_set_scale.m_offset;
        Regroup::Party party = Regroup::Extras(module);
        original(object, scale, ticks);
        if (party.count > 0 && object == party.anchor) {
            for (int k = 0; k < party.count; ++k) original(party.unit[k], scale, ticks);
            LOG_INFO("[HZ] set_scale {} ticks {} reached {} extra(s)", scale, ticks, party.count);
            return;
        }
        if (Regroup::Records(module) >= 3) {
            int kart = Regroup::Kart(module);
            if (kart != -1 && object == kart) {
                Regroup::Karts spares = Regroup::SpareKarts(module, kart);
                for (int s = 0; s < spares.count; ++s) original(spares.handle[s], scale, ticks);
                if (spares.count > 0)
                    LOG_INFO("[HZ] set_scale {} ticks {} reached {} spare kart(s)", scale, ticks, spares.count);
            }
        }
    }

    Halo1Entry(entry_max_vitality, OFFSET_HALO1_PF_SCRIPT_MAX_VITALITY, __int64, script_max_vitality, int unit,
               float health, float shield) {
        auto original = (__int64 (*)(int, float, float))entry_max_vitality.m_pOriginal;
        __int64 module = entry_max_vitality.m_target - entry_max_vitality.m_offset;
        Regroup::Party party = Regroup::Extras(module);
        __int64 result = original(unit, health, shield);
        if (party.count > 0 && unit == party.anchor) {
            for (int k = 0; k < party.count; ++k) original(party.unit[k], health, shield);
            LOG_INFO("[HZ] max_vitality ({}, {}) reached {} extra(s)", health, shield, party.count);
        }
        return result;
    }
}
