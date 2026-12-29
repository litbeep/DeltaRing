// Halo CE script lists, co-op respawns, checkpoints and wait-for-everyone triggers with 3 to 16 players: scripts share
// 128 list entries and each (players) takes one per player until the end of the tick's scripts, so unkept lists are
// reused within a tick. Co-op respawns and checkpoints succeed when a teammate is safe instead of failing when anyone
// anywhere is in danger. Scripts waiting on volume_test_objects_all either let one player trigger or bring the rest in
// when subsequent statements close the area behind them.
#include "halo1.h"

#include "global/Global.h"
#include "mcc/online/RespawnChoice.h"

#include <cstring>
#include <vector>

namespace Halo1::Entry::Crowd {
    bool Campaign(__int64 module) { return *(void**)(module + OFFSET_HALO1_PV_GAME_ENGINE) == nullptr; }

    int Tick(__int64 module) {
        char* time = *(char**)(module + OFFSET_HALO1_PV_GAME_TIME);
        return time ? *(int*)(time + 12) : -1;
    }

    char* TryGet(__int64 module, int object, unsigned mask) {
        return ((char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET))(object, mask);
    }

    template<class Visit>
    void EachObject(__int64 module, unsigned char type, Visit visit) {
        char* objects = *(char**)(module + OFFSET_HALO1_PV_OBJECTS);
        if (objects == nullptr) return;
        int capacity = *(short*)(objects + 32);
        char* entries = objects + *(int*)(objects + 52);
        for (int i = 0; i < capacity; ++i) {
            char* entry = entries + 12 * i;
            unsigned short salt = *(unsigned short*)entry;
            if (salt != 0 && (unsigned char)entry[3] == type && visit((int)((unsigned)salt << 16 | (unsigned)i)))
                return;
        }
    }

    bool Grounded(__int64 module, int unit, char* data, char** root_out = nullptr) {
        int root = unit;
        char* root_data = data;
        for (int depth = 0; depth < 16; ++depth) {
            int parent = *(int*)(root_data + 216);
            if (parent == -1) break;
            char* parent_data = TryGet(module, parent, 3);
            if (parent_data == nullptr) {
                root = parent;
                break;
            }
            root = parent;
            root_data = parent_data;
        }
        if (root_out) *root_out = root_data;
        if (root == unit) return (data[1240] & 1) == 0;
        char* vehicle = TryGet(module, root, 2);
        return vehicle != nullptr && vehicle[1244] == 0;
    }

    bool EnemyProjectileNear(__int64 module, const float pos[3]) {
        constexpr float kDanger2 = 15.0f * 15.0f;
        bool danger = false;
        EachObject(module, 5, [&](int handle) {
            char* data = TryGet(module, handle, 0x20);
            if (data == nullptr || *(int*)(data + 124) != -1 || *(int*)(data + 216) != -1) return false;
            const float* at = (const float*)(data + 92);
            float dx = at[0] - pos[0], dy = at[1] - pos[1], dz = at[2] - pos[2];
            if (dx * dx + dy * dy + dz * dz <= kDanger2) {
                danger = true;
                return true;
            }
            return false;
        });
        return danger;
    }

    bool EnemiesAttackingUnit(__int64 module, int unit, char mode) {
        char* props = *(char**)(module + OFFSET_HALO1_PV_PROPS);
        if (props == nullptr) return false;
        int capacity = *(short*)(props + 32);
        char* entries = props + *(int*)(props + 52);
        std::vector<char*> cleared;
        cleared.reserve(64);
        for (int i = 0; i < capacity; ++i) {
            char* prop = entries + 264 * i;
            if (*(short*)prop == 0 || (prop[259] & 1) == 0 || *(int*)(prop + 8) == unit) continue;
            prop[259] = (char)(prop[259] & ~1);
            cleared.push_back(prop);
        }
        char attacking = ((char (*)(char))(module + OFFSET_HALO1_PF_ENEMIES_ATTACKING))(mode);
        for (char* prop : cleared) prop[259] = (char)(prop[259] | 1);
        return attacking != 0;
    }

    namespace Lists {
        EntryFeature("Halo CE shared (players) script lists",
                     OFFSET_HALO1_PV_GAME_ENGINE,
                     OFFSET_HALO1_PV_PLAYERS,
                     OFFSET_HALO1_PV_OBJECT_LISTS,
                     OFFSET_HALO1_PF_OBJECT_LIST_FIRST,
                     OFFSET_HALO1_PF_OBJECT_LIST_NEXT);

        int s_list = -1;

        void Update() { s_list = -1; }

        bool Reusable(__int64 module, int list) {
            if (list == -1) return false;
            char* lists = *(char**)(module + OFFSET_HALO1_PV_OBJECT_LISTS);
            if (lists == nullptr) return false;
            int index = list & 0xFFFF;
            unsigned short salt = (unsigned short)((unsigned)list >> 16);
            if (salt == 0 || index >= *(short*)(lists + 32)) return false;
            char* entry = lists + *(int*)(lists + 52) + 12 * index;
            // Kept lists are mutated once per variable when an object dies, so never share one.
            if (*(unsigned short*)entry != salt || *(short*)(entry + 4) != 0) return false;

            int expected[Regroup::kPlayers];
            int count = 0;
            for (int i = Regroup::kPlayers - 1; i >= 0; --i) {
                int unit = Regroup::Unit(module, i);
                if (unit != -1) expected[count++] = unit;
            }
            if (*(short*)(entry + 6) != count) return false;

            int iterator = 0;
            for (int i = 0; i < count; ++i) {
                int obj = i == 0
                    ? ((int (*)(unsigned short, int*))(module + OFFSET_HALO1_PF_OBJECT_LIST_FIRST))(
                        (unsigned short)list, &iterator)
                    : ((int (*)(__int64, int*))(module + OFFSET_HALO1_PF_OBJECT_LIST_NEXT))(0, &iterator);
                if (obj != expected[i]) return false;
            }
            if (count == 0)
                return ((int (*)(unsigned short, int*))(module + OFFSET_HALO1_PF_OBJECT_LIST_FIRST))(
                    (unsigned short)list, &iterator) == -1;
            return ((int (*)(__int64, int*))(module + OFFSET_HALO1_PF_OBJECT_LIST_NEXT))(0, &iterator) == -1;
        }

        Halo1Entry(entry_players_list, OFFSET_HALO1_PF_PLAYERS_LIST, int, players_list) {
            auto original = (players_list_t)entry_players_list.m_pOriginal;
            __int64 module = entry_players_list.m_target - entry_players_list.m_offset;
            if (!entry_feature->Available() || !Campaign(module) || Regroup::Records(module) < 3)
                return original();
            if (Reusable(module, s_list)) return s_list;
            s_list = original();
            return s_list;
        }
    }

    namespace Respawn {
        EntryFeature("Halo CE crowd co-op respawn",
                     OFFSET_HALO1_PV_GAME_ENGINE,
                     OFFSET_HALO1_PV_PLAYERS,
                     OFFSET_HALO1_PV_OBJECTS,
                     OFFSET_HALO1_PV_PROPS,
                     OFFSET_HALO1_PV_RESPAWN_GLOBALS,
                     OFFSET_HALO1_PV_RESPAWN_TICKS,
                     OFFSET_HALO1_PF_OBJECT_TRY_AND_GET,
                     OFFSET_HALO1_PF_ENEMIES_ATTACKING);

        int s_beside = -1;

        bool AnyoneWaiting(__int64 module) {
            for (int i = 0; i < Regroup::kPlayers; ++i)
                if (Regroup::Exists(module, i) && Regroup::Unit(module, i) == -1) return true;
            return false;
        }

        void Beside(__int64 module, int* other, void** where) {
            if (s_beside == -1) return;
            char* data = TryGet(module, s_beside, 3);
            if (data == nullptr) return;
            *other = s_beside;
            *where = data + 92;
        }

        Halo1Entry(entry_coop_respawn, OFFSET_HALO1_PF_COOP_RESPAWN, char, coop_respawn) {
            auto original = (coop_respawn_t)entry_coop_respawn.m_pOriginal;
            __int64 module = entry_coop_respawn.m_target - entry_coop_respawn.m_offset;
            if (!entry_feature->Available() || !Campaign(module) || HotJoin::Participants(module) < 3)
                return original();
            if (!AnyoneWaiting(module)) return original();

            char* globals = *(char**)(module + OFFSET_HALO1_PV_RESPAWN_GLOBALS);
            if (globals == nullptr) return original();

            short ticks = *(short*)(module + OFFSET_HALO1_PV_RESPAWN_TICKS);
            if (ticks % 15 != 0) return 0; // twice a second is enough

            MCC::Online::RespawnChoice::Mate mates[Regroup::kPlayers];
            int units[Regroup::kPlayers];
            int indices[Regroup::kPlayers];
            int count = 0;
            for (int i = 0; i < Regroup::kPlayers; ++i) {
                int unit = Regroup::Unit(module, i);
                if (unit == -1) continue;
                char* data = TryGet(module, unit, 3);
                if (data == nullptr) continue;

                const float* pos = (const float*)(data + 92);
                bool grounded = Grounded(module, unit, data);
                bool safe = grounded && !EnemyProjectileNear(module, pos) && !EnemiesAttackingUnit(module, unit, 1);
                mates[count] = {pos[0], pos[1], pos[2], grounded, safe};
                units[count] = unit;
                indices[count] = i;
                ++count;
            }

            bool waited = ticks >= 390; // 90 game delay + 300 (10 s)
            int pick = MCC::Online::RespawnChoice::Pick(mates, count, waited);
            if (pick == -1) {
                *(short*)(globals + 130) = 2;
                return 0;
            }

            s_beside = units[pick];
            globals[126] |= 8; // skip the map-wide danger tests for this call only
            char result = original();
            s_beside = -1;
            globals[126] &= ~8;
            LOG_INFO("[RB] respawn beside player {} after {} ticks{}", indices[pick], ticks,
                     waited ? ", still in danger" : "");
            return result;
        }
    }

    namespace Checkpoint {
        EntryFeature("Halo CE crowd checkpoints",
                     OFFSET_HALO1_PV_GAME_ENGINE,
                     OFFSET_HALO1_PV_GAME_TIME,
                     OFFSET_HALO1_PV_PLAYERS,
                     OFFSET_HALO1_PV_OBJECTS,
                     OFFSET_HALO1_PV_PROPS,
                     OFFSET_HALO1_PF_OBJECT_TRY_AND_GET,
                     OFFSET_HALO1_PF_ENEMIES_ATTACKING);

        bool LiveGrenadeNear(__int64 module, const float pos[3]) {
            constexpr float kDanger2 = 8.0f * 8.0f;
            constexpr unsigned char kTypes[] = {2, 3, 4};
            bool danger = false;
            for (unsigned char type : kTypes) {
                EachObject(module, type, [&](int handle) {
                    char* data = TryGet(module, handle, 1u << type);
                    if (data == nullptr || *(short*)(data + 452) <= 0) return false;
                    const float* at = (const float*)(data + 92);
                    float dx = at[0] - pos[0], dy = at[1] - pos[1], dz = at[2] - pos[2];
                    if (dx * dx + dy * dy + dz * dz <= kDanger2) {
                        danger = true;
                        return true;
                    }
                    return false;
                });
                if (danger) return true;
            }
            return false;
        }

        bool DangerousUnitNear(__int64 module, const float pos[3]) {
            constexpr float kDanger2 = 15.0f * 15.0f;
            constexpr unsigned char kTypes[] = {0, 1};
            bool danger = false;
            for (unsigned char type : kTypes) {
                EachObject(module, type, [&](int handle) {
                    char* data = TryGet(module, handle, 3);
                    if (data == nullptr) return false;
                    unsigned char s = (unsigned char)data[643];
                    if (!((s == 33 && data[621] != 3) || ((s == 24 || s == 25) && (data[632] & 4) == 0)))
                        return false;
                    const float* at = (const float*)(data + 92);
                    float dx = at[0] - pos[0], dy = at[1] - pos[1], dz = at[2] - pos[2];
                    if (dx * dx + dy * dy + dz * dz <= kDanger2) {
                        danger = true;
                        return true;
                    }
                    return false;
                });
                if (danger) return true;
            }
            return false;
        }

        bool Safe(__int64 module, int unit) {
            char* data = TryGet(module, unit, 3);
            if (data == nullptr) return false;
            char* root_data = nullptr;
            if (!Grounded(module, unit, data, &root_data)) return false;
            if ((*(int*)(root_data + 16) & 0x200000) != 0) return false;
            const float* pos = (const float*)(data + 92);
            if (EnemyProjectileNear(module, pos)) return false;
            if (LiveGrenadeNear(module, pos)) return false;
            if (DangerousUnitNear(module, pos)) return false;
            return !EnemiesAttackingUnit(module, unit, 0);
        }

        Halo1Entry(entry_safe_to_save, OFFSET_HALO1_PF_SAFE_TO_SAVE, char, safe_to_save) {
            auto original = (safe_to_save_t)entry_safe_to_save.m_pOriginal;
            if (original()) return 1;
            __int64 module = entry_safe_to_save.m_target - entry_safe_to_save.m_offset;
            if (!entry_feature->Available() || !Campaign(module) || HotJoin::Participants(module) < 3) return 0;
            for (int i = 0; i < Regroup::kPlayers; ++i) {
                int unit = Regroup::Unit(module, i);
                if (unit == -1 || !Safe(module, unit)) continue;
                int tick = Tick(module);
                static int logged = -1000;
                if (tick < logged || tick - logged >= 150) {
                    logged = tick;
                    LOG_INFO("[CP] safe to save: player {} is, not everybody", i);
                }
                return 1;
            }
            return 0;
        }
    }

    namespace Gate {
        ::AlphaRing::Feature gate_feature{"Halo CE wait-for-everyone triggers",
                                          {OFFSET_HALO1_PV_GAME_ENGINE, OFFSET_HALO1_PV_GAME_TIME,
                                           OFFSET_HALO1_PV_PLAYERS, OFFSET_HALO1_PV_OBJECT_LISTS,
                                           OFFSET_HALO1_PV_HS_RUNTIME, OFFSET_HALO1_PV_HS_THREADS,
                                           OFFSET_HALO1_PV_HS_SYNTAX, OFFSET_HALO1_PV_HS_FUNCTIONS,
                                           OFFSET_HALO1_PF_OBJECT_LIST_FIRST, OFFSET_HALO1_PF_OBJECT_LIST_NEXT,
                                           OFFSET_HALO1_PF_OBJECT_IN_TRIGGER}};

        char* Node(__int64 module, int handle) {
            if (handle == -1) return nullptr;
            char* syntax = *(char**)(module + OFFSET_HALO1_PV_HS_SYNTAX);
            if (syntax == nullptr) return nullptr;
            int index = handle & 0xFFFF;
            short salt = (short)((unsigned)handle >> 16);
            if (index >= *(short*)(syntax + 32)) return nullptr;
            char* node = syntax + *(int*)(syntax + 52) + 20 * index;
            return *(short*)node == salt ? node : nullptr;
        }

        const char* Function(__int64 module, char* node) {
            if (node == nullptr) return nullptr;
            unsigned short flags = *(unsigned short*)(node + 6);
            if ((flags & 3) != 0) return nullptr; // constant/variable or script call
            int index = *(short*)(node + 2);
            if (index < 0 || index > 476) return nullptr;
            char* const* functions = (char* const*)(module + OFFSET_HALO1_PV_HS_FUNCTIONS);
            const char* def = functions[index];
            return def ? *(const char* const*)(def + 8) : nullptr;
        }

        // Is the call's list (players)? An empty list of actors counts as arrived, scripts rely on it.
        bool OfPlayers(__int64 module, char* call) {
            char* node = call;
            for (int offset : {16, 8, 8}) { // function name, volume, list
                node = Node(module, *(int*)(node + offset));
                if (node == nullptr) return false;
            }
            const char* name = Function(module, node);
            return name != nullptr && std::strcmp(name, "players") == 0;
        }

        // The running script is in (sleep_until (volume_test_objects_all V (players))), maybe with and / or around the
        // test. Under `not`, or in an `if`, it doesn't wait for anybody to arrive.
        bool Waiting(__int64 module, int* sleep_node) {
            char* runtime = *(char**)(module + OFFSET_HALO1_PV_HS_RUNTIME);
            char* threads = *(char**)(module + OFFSET_HALO1_PV_HS_THREADS);
            if (runtime == nullptr || threads == nullptr) return false;
            int thread = *(int*)(runtime + 8);
            if (thread == -1) return false;
            int tindex = thread & 0xFFFF;
            if (tindex >= *(short*)(threads + 32)) return false;
            char* record = threads + *(int*)(threads + 52) + 1300 * tindex;
            if (*(unsigned short*)record != (unsigned short)((unsigned)thread >> 16)) return false;

            short sp = *(short*)(record + 6);
            for (int step = 0; step < 32; ++step) {
                if (sp < 0 || sp > 1300 - 36) return false;
                int handle = *(int*)(record + sp + 20);
                char* node = Node(module, handle);
                const char* name = Function(module, node);
                if (name == nullptr) return false;
                if (step == 0) {
                    if (std::strcmp(name, "volume_test_objects_all") != 0 || !OfPlayers(module, node)) return false;
                } else if (std::strcmp(name, "sleep_until") == 0) {
                    *sleep_node = handle;
                    return true;
                } else if (std::strcmp(name, "and") != 0 && std::strcmp(name, "or") != 0) {
                    return false;
                }
                short prev = *(short*)(record + sp + 34);
                if (prev < 0 || prev >= sp) return false; // the outermost frame is at 0
                sp = prev;
            }
            return false;
        }

        bool IsClosingCall(__int64 module, char* node) {
            const char* name = Function(module, node);
            if (name == nullptr) return false;
            if (std::strcmp(name, "device_set_position") != 0 &&
                std::strcmp(name, "device_set_position_immediate") != 0 &&
                std::strcmp(name, "device_group_set") != 0 &&
                std::strcmp(name, "device_group_set_immediate") != 0 &&
                std::strcmp(name, "device_set_power") != 0)
                return false;
            char* first = Node(module, *(int*)(node + 16));
            if (first == nullptr) return false;
            char* last = nullptr;
            for (int arg = *(int*)(first + 8); arg != -1; arg = *(int*)(last + 8)) {
                last = Node(module, arg);
                if (last == nullptr) return false;
            }
            if (last == nullptr) return false;
            unsigned short flags = *(unsigned short*)(last + 6);
            if ((flags & 1) == 0 || (flags & 4) != 0) return false; // constant, not a global variable
            int data = *(int*)(last + 16);
            float value = 0.0f;
            std::memcpy(&value, &data, sizeof value);
            return value == 0.0f;
        }

        bool SubtreeCloses(__int64 module, int handle, int depth, int* budget) {
            if (depth > 32 || *budget <= 0) return false;
            char* node = Node(module, handle);
            if (node == nullptr) return false;
            --(*budget);
            if ((*(unsigned short*)(node + 6) & 3) != 0) return false; // non-call or script call
            if (IsClosingCall(module, node)) return true;
            char* first = Node(module, *(int*)(node + 16));
            if (first == nullptr) return false;
            for (int arg = *(int*)(first + 8); arg != -1;) {
                char* next = Node(module, arg);
                if (next == nullptr) return false;
                if (SubtreeCloses(module, arg, depth + 1, budget)) return true;
                arg = *(int*)(next + 8);
            }
            return false;
        }

        // Does the script shut a door or switch a device off before it waits again? That would lock out whoever is outside.
        bool Closes(__int64 module, int sleep_handle) {
            char* sleep_node = Node(module, sleep_handle);
            if (sleep_node == nullptr) return false;
            int budget = 4096;
            for (int sib = *(int*)(sleep_node + 8); sib != -1 && budget > 0;) {
                char* node = Node(module, sib);
                if (node == nullptr) break;
                const char* name = Function(module, node);
                if (name != nullptr && std::strcmp(name, "sleep_until") == 0) break;
                if (SubtreeCloses(module, sib, 0, &budget)) return true;
                sib = *(int*)(node + 8);
            }
            return false;
        }

        char Test(__int64 module, short volume, int list, char everybody) {
            if (!gate_feature.Available() || !Campaign(module) || HotJoin::Participants(module) < 3) return everybody;

            int units[Regroup::kPlayers];
            int players[Regroup::kPlayers];
            int count = 0;
            if (list != -1) {
                int iterator = 0;
                auto first = (int (*)(unsigned short, int*))(module + OFFSET_HALO1_PF_OBJECT_LIST_FIRST);
                auto next = (int (*)(__int64, int*))(module + OFFSET_HALO1_PF_OBJECT_LIST_NEXT);
                for (int obj = first((unsigned short)list, &iterator); obj != -1; obj = next(0, &iterator)) {
                    if (count >= Regroup::kPlayers) return everybody;
                    int player = -1;
                    for (int i = 0; i < Regroup::kPlayers; ++i) {
                        if (Regroup::Unit(module, i) == obj) {
                            player = i;
                            break;
                        }
                    }
                    if (player == -1) return everybody;
                    units[count] = obj;
                    players[count] = player;
                    ++count;
                }
            }
            if (everybody != 0 && count > 0) return everybody;

            int sleep_node = -1;
            if (!Waiting(module, &sleep_node)) return everybody;
            if (count == 0) return 0; // nobody has a body: that's not an arrival
            if (everybody != 0) return everybody;

            auto in_trigger = (char (*)(short, int))(module + OFFSET_HALO1_PF_OBJECT_IN_TRIGGER);
            int inside[Regroup::kPlayers];
            int inside_count = 0;
            int outside[Regroup::kPlayers];
            int outside_players[Regroup::kPlayers];
            int outside_count = 0;
            for (int k = 0; k < count; ++k) {
                if (in_trigger(volume, units[k]) != 0) {
                    inside[inside_count++] = units[k];
                } else {
                    outside[outside_count] = units[k];
                    outside_players[outside_count] = players[k];
                    ++outside_count;
                }
            }
            if (inside_count == 0) return 0;

            const char* name = Regroup::VolumeName(module, volume);
            if (name == nullptr) name = "?";
            int tick = Tick(module);
            if (!Closes(module, sleep_node)) {
                static int logged_one = -1000;
                if (tick < logged_one || tick - logged_one >= 150) {
                    logged_one = tick;
                    LOG_INFO("[GT] {}: one player is enough", name);
                }
                return 1;
            }

            int missing = -1;
            for (int k = 0; k < outside_count; ++k) {
                if (Regroup::Bring(module, outside[k], inside, inside_count, volume) &&
                    in_trigger(volume, outside[k]) != 0) {
                    inside[inside_count++] = outside[k];
                    LOG_INFO("[GT] {}: player {} brought", name, outside_players[k]);
                } else if (missing == -1) {
                    missing = outside_players[k];
                }
            }
            if (missing == -1) return 1;
            static int logged_room = -1000;
            if (tick < logged_room || tick - logged_room >= 150) {
                logged_room = tick;
                LOG_INFO("[GT] {}: no room for player {}", name, missing);
            }
            return 0;
        }
    }
}
