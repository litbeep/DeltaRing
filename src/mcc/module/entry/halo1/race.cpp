// Added karts count in Cursed Halo's races: kart14 and each spare keep their own checkpoint progress in the last
// unused entries of the hs globals array, so it stays in lockstep and is saved with checkpoints. The script's test
// of kart14 is answered from the furthest player kart (for checkpoints) or any occupied kart (for item boxes, whose
// roll redirects list_get and vehicle_test_seat to that kart), the blue shell targets the leading player kart, the
// lightning flashes on all of them, and the outro camera follows the furthest kart.
#include "halo1.h"

#include "global/Global.h"

#include <cstring>

namespace Halo1::Entry::Race {
    EntryFeature("Halo CE karts in races", OFFSET_HALO1_PV_HS_GLOBALS, OFFSET_HALO1_PV_HS_RUNTIME,
                 OFFSET_HALO1_PV_SCENARIO, OFFSET_HALO1_PV_GAME_ENGINE, OFFSET_HALO1_PV_GAME_TIME,
                 OFFSET_HALO1_PF_OBJECT_IN_TRIGGER, OFFSET_HALO1_PF_OBJECT_TRY_AND_GET, OFFSET_HALO1_PF_TAG_GET_NAME,
                 OFFSET_HALO1_PF_SCRIPT_LIST_GET, OFFSET_HALO1_PF_SCRIPT_TEST_SEAT,
                 OFFSET_HALO1_PF_SCRIPT_ATTACH, OFFSET_HALO1_PF_SCRIPT_EFFECT_ON_MARKER, OFFSET_HALO1_PF_CAMERA_SET);

    constexpr int kMaxKarts = (Regroup::kPlayers - 1) / 2;
    constexpr int kSlots = kMaxKarts + 1;
    constexpr int kTableEntries = 2 * kSlots;
    constexpr int kMaxCheckpoints = 5;

    struct HsGlobals {
        char* base = nullptr;
        int capacity = 0;
        int used = 0;
        int data_offset = 0;

        int32_t* Value(int index) const { return (int32_t*)(base + data_offset + 8 * index + 4); }
        int TableStart() const { return capacity - kTableEntries; }
    };

    struct RaceGlobals {
        bool go = false;
        bool finish = false;
        int arp14 = 0;
        int checkpoints = 0;
        short checkpoint[kMaxCheckpoints] = {};
    };

    struct Pair {
        int handle = -1;
        int progress = 0;
    };

    struct Roll {
        int tick = -1;
        int thread = -1;
        int kart = -1;
        int driver = -1;
        int passenger = -1;
        bool logged = false;
    };

    thread_local Roll t_roll;
    thread_local bool t_testing = false;

    bool Campaign(__int64 module) { return *(void**)(module + OFFSET_HALO1_PV_GAME_ENGINE) == nullptr; }

    int Tick(__int64 module) {
        char* time = *(char**)(module + OFFSET_HALO1_PV_GAME_TIME);
        return time ? *(int*)(time + 12) : -1;
    }

    int ScriptThread(__int64 module) {
        char* runtime = *(char**)(module + OFFSET_HALO1_PV_HS_RUNTIME);
        return runtime ? *(int*)(runtime + 8) : -1;
    }

    bool RollActive(__int64 module) {
        return t_roll.tick != -1 && t_roll.tick == Tick(module) && t_roll.thread == ScriptThread(module);
    }

    bool Rolling(__int64 module) {
        if (!entry_feature->Available() || !RollActive(module)) return false;
        if (!t_roll.logged) {
            t_roll.logged = true;
            LOG_INFO("[RC] item box for kart {:x}", (unsigned)t_roll.kart);
        }
        return true;
    }

    // Highest-progress valid entry in `table`, optionally filtered by `allowed` and tie-broken by smallest `tie_d2`.
    bool BestKart(const Pair table[kSlots], Pair* out, const bool allowed[kSlots] = nullptr,
                  const float tie_d2[kSlots] = nullptr) {
        bool any = false;
        float best_d2 = 0.0f;
        for (int i = 0; i < kSlots; ++i) {
            if (table[i].handle == -1 || (allowed && !allowed[i])) continue;
            bool better = !any || table[i].progress > out->progress;
            if (!better && tie_d2 && table[i].progress == out->progress) better = tie_d2[i] < best_d2;
            if (better) {
                *out = table[i];
                best_d2 = tie_d2 ? tie_d2[i] : 0.0f;
                any = true;
            }
        }
        return any;
    }

    // Centre of a trigger volume: axes x = forward, z = up, y = up x forward; corner + axes * extents / 2.
    bool VolumeCentre(__int64 module, short volume, Regroup::Point* out) {
        char* scenario = *(char**)(module + OFFSET_HALO1_PV_SCENARIO);
        char* volumes = scenario ? Regroup::TagBlock(module, *(int*)(scenario + 0x364)) : nullptr;
        int count = scenario ? *(int*)(scenario + 0x360) : 0;
        if (volumes == nullptr || volume < 0 || volume >= count) return false;
        char* v = volumes + 0x60 * volume;
        auto f = *(const Regroup::Point*)(v + 48);
        auto u = *(const Regroup::Point*)(v + 60);
        auto c = *(const Regroup::Point*)(v + 72);
        auto e = *(const Regroup::Point*)(v + 84);
        Regroup::Point l{u.y * f.z - u.z * f.y, u.z * f.x - u.x * f.z, u.x * f.y - u.y * f.x};
        float hx = e.x * 0.5f, hy = e.y * 0.5f, hz = e.z * 0.5f;
        *out = {c.x + f.x * hx + l.x * hy + u.x * hz, c.y + f.y * hx + l.y * hy + u.y * hz,
                c.z + f.z * hx + l.z * hy + u.z * hz};
        return true;
    }

    // Player units seated in `kart` by seat label; true if either seat is occupied.
    bool KartSeats(__int64 module, int kart, int* driver, int* passenger) {
        *driver = -1;
        *passenger = -1;
        auto get = (char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET);
        for (int p = 0; p < Regroup::kPlayers; ++p) {
            int unit = Regroup::Unit(module, p);
            if (unit == -1 || Regroup::Vehicle(module, unit) != kart) continue;
            char* data = get(unit, 3);
            if (data == nullptr) continue;
            const char* label = Regroup::SeatLabel(module, kart, nullptr, *(int16_t*)(data + 720));
            if (label == nullptr) continue;
            if (_stricmp(label, "WS-driver") == 0) *driver = unit;
            else if (_stricmp(label, "WS-passenger") == 0) *passenger = unit;
        }
        return *driver != -1 || *passenger != -1;
    }

    bool ReadHs(__int64 module, HsGlobals* out) {
        char* hs = *(char**)(module + OFFSET_HALO1_PV_HS_GLOBALS);
        if (hs == nullptr) return false;
        int capacity = *(int16_t*)(hs + 32);
        int stride = *(uint16_t*)(hs + 34);
        int used = *(int16_t*)(hs + 46);
        int data_offset = *(int32_t*)(hs + 52);
        if (stride != 8 || capacity < kTableEntries || used > capacity - kTableEntries || data_offset <= 0)
            return false;
        *out = {hs, capacity, used, data_offset};
        return true;
    }

    // Pointer to a scenario global's 4-byte value in the hs globals array, or nullptr if missing.
    void* GlobalValue(__int64 module, const HsGlobals& hs, const char* name) {
        char* scenario = *(char**)(module + OFFSET_HALO1_PV_SCENARIO);
        if (scenario == nullptr) return nullptr;
        int count = *(int32_t*)(scenario + 0x4A8);
        char* globals = Regroup::TagBlock(module, *(int32_t*)(scenario + 0x4AC));
        if (globals == nullptr || count <= 0) return nullptr;
        int base = hs.used - count;
        if (base < 0) return nullptr;
        for (int k = 0; k < count; ++k) {
            if (_stricmp(globals + 92 * k, name) == 0) {
                int index = base + k;
                if (index >= hs.used || index >= hs.TableStart()) return nullptr;
                return hs.Value(index);
            }
        }
        return nullptr;
    }

    bool ReadGlobals(__int64 module, const HsGlobals& hs, RaceGlobals* out) {
        auto* go = (const uint8_t*)GlobalValue(module, hs, "go");
        auto* finish = (const uint8_t*)GlobalValue(module, hs, "finish");
        auto* arp14 = (const int16_t*)GlobalValue(module, hs, "arp14");
        auto* checkpoints = (const int16_t*)GlobalValue(module, hs, "const_checkpoints");
        if (!go || !finish || !arp14 || !checkpoints) return false;
        if (*checkpoints < 1 || *checkpoints > kMaxCheckpoints) return false;
        static const char* const kNames[kMaxCheckpoints] = {"const_checkpoint00", "const_checkpoint01",
                                                            "const_checkpoint02", "const_checkpoint03",
                                                            "const_checkpoint04"};
        out->go = *go != 0;
        out->finish = *finish != 0;
        out->arp14 = *arp14;
        out->checkpoints = *checkpoints;
        for (int i = 0; i < kMaxCheckpoints; ++i) {
            auto* volume = (const int16_t*)GlobalValue(module, hs, kNames[i]);
            if (volume == nullptr) return false;
            out->checkpoint[i] = *volume;
        }
        return true;
    }

    void ReadTable(const HsGlobals& hs, Pair table[kSlots]) {
        int start = hs.TableStart();
        for (int i = 0; i < kSlots; ++i) {
            table[i].handle = *hs.Value(start + 2 * i);
            table[i].progress = *hs.Value(start + 2 * i + 1);
        }
    }

    void WriteTable(const HsGlobals& hs, const Pair table[kSlots]) {
        int start = hs.TableStart();
        for (int i = 0; i < kSlots; ++i) {
            *hs.Value(start + 2 * i) = table[i].handle;
            *hs.Value(start + 2 * i + 1) = table[i].progress;
        }
    }

    int CurrentKarts(__int64 module, int karts[kSlots]) {
        if (Regroup::Records(module) < 3) return 0;
        int kart14 = Regroup::Kart(module);
        if (kart14 == -1) return 0;
        Regroup::Karts spares = Regroup::SpareKarts(module, kart14);
        if (spares.count == 0) return 0;
        karts[0] = kart14;
        int count = 1;
        for (int s = 0; s < spares.count && count < kSlots; ++s) karts[count++] = spares.handle[s];
        return count;
    }

    void Forget(__int64 module, int kart) {
        if (!entry_feature->Available() || !Campaign(module) || kart == -1) return;
        HsGlobals hs;
        if (!ReadHs(module, &hs)) return;
        int start = hs.TableStart();
        for (int i = 0; i < kSlots; ++i) {
            int32_t* handle = hs.Value(start + 2 * i);
            if (*handle == kart) *handle = -1;
        }
    }

    void Update(__int64 module) {
        if (!entry_feature->Available() || !Campaign(module)) return;
        int karts[kSlots];
        int count = CurrentKarts(module, karts);
        if (count == 0) return;
        HsGlobals hs;
        RaceGlobals rg;
        if (!ReadHs(module, &hs) || !ReadGlobals(module, hs, &rg)) return;
        if (rg.finish) return;

        Pair next[kSlots];
        if (!rg.go) {
            for (int i = 0; i < count; ++i) next[i] = {karts[i], 0};
            WriteTable(hs, next);
            return;
        }

        Pair old[kSlots];
        ReadTable(hs, old);
        bool known[kSlots] = {};
        int progress[kSlots] = {};
        for (int k = 0; k < count; ++k) {
            for (int i = 0; i < kSlots; ++i) {
                if (old[i].handle == karts[k]) {
                    known[k] = true;
                    progress[k] = old[i].progress;
                    break;
                }
            }
        }

        bool occupied[kSlots] = {};
        for (int p = 0; p < Regroup::kPlayers; ++p) {
            int unit = Regroup::Unit(module, p);
            if (unit == -1) continue;
            int veh = Regroup::Vehicle(module, unit);
            for (int j = 0; j < count; ++j)
                if (veh == karts[j]) occupied[j] = true;
        }

        if (!known[0]) progress[0] = rg.arp14;
        for (int k = 1; k < count; ++k) {
            if (known[k]) continue;
            Regroup::Point at = Regroup::Origin(module, karts[k]);
            int best = -1;
            float best_d2 = 0.0f;
            for (int j = 0; j < count; ++j) {
                if (j == k || !known[j] || !occupied[j]) continue;
                Regroup::Point there = Regroup::Origin(module, karts[j]);
                float x = at.x - there.x, y = at.y - there.y, z = at.z - there.z;
                float d2 = x * x + y * y + z * z;
                if (best == -1 || d2 < best_d2) {
                    best = j;
                    best_d2 = d2;
                }
            }
            if (best != -1) {
                progress[k] = progress[best];
                LOG_INFO("[RC] kart {:x} adopted progress {} from kart {:x}", (unsigned)karts[k], progress[k],
                         (unsigned)karts[best]);
            } else {
                progress[k] = rg.arp14;
                LOG_INFO("[RC] kart {:x} adopted progress {} from arp14", (unsigned)karts[k], progress[k]);
            }
        }

        // Outside a script test, hazards.cpp's hook on object_in_trigger passes straight through.
        auto in_trigger = (char (*)(short, int))(module + OFFSET_HALO1_PF_OBJECT_IN_TRIGGER);
        for (int k = 0; k < count; ++k) {
            int p = progress[k] < 0 ? 0 : progress[k];
            short volume = rg.checkpoint[p % rg.checkpoints];
            if (in_trigger(volume, karts[k])) {
                ++progress[k];
                LOG_INFO("[RC] kart {:x} passed checkpoint {} in lap {}", (unsigned)karts[k], p % rg.checkpoints + 1,
                         p / rg.checkpoints + 1);
            }
            next[k] = {karts[k], progress[k]};
        }
        WriteTable(hs, next);
    }

    int LeadingKart(__int64 module, const int karts[kSlots], int count) {
        HsGlobals hs;
        RaceGlobals rg;
        if (!ReadHs(module, &hs) || !ReadGlobals(module, hs, &rg)) return karts[0];
        Pair table[kSlots];
        ReadTable(hs, table);
        bool allowed[kSlots] = {};
        float tie_d2[kSlots] = {};
        for (int i = 0; i < kSlots; ++i) {
            if (table[i].handle == -1) continue;
            int driver = -1, passenger = -1;
            bool in_list = false;
            for (int k = 0; k < count && !in_list; ++k) in_list = table[i].handle == karts[k];
            if (!in_list || !KartSeats(module, table[i].handle, &driver, &passenger)) continue;
            allowed[i] = true;
            int p = table[i].progress < 0 ? 0 : table[i].progress;
            Regroup::Point at = Regroup::Origin(module, table[i].handle), centre{};
            if (VolumeCentre(module, rg.checkpoint[p % rg.checkpoints], &centre)) {
                float x = at.x - centre.x, y = at.y - centre.y, z = at.z - centre.z;
                tie_d2[i] = x * x + y * y + z * z;
            }
        }
        Pair best;
        return BestKart(table, &best, allowed, tie_d2) ? best.handle : karts[0];
    }

    bool Test(__int64 module, short volume, int object, bool* result) {
        if (t_testing) return false;
        t_roll = {};
        if (!entry_feature->Available() || !Campaign(module)) return false;
        int karts[kSlots];
        int count = CurrentKarts(module, karts);
        if (count == 0 || object != karts[0]) return false;
        HsGlobals hs;
        RaceGlobals rg;
        if (ReadHs(module, &hs) && ReadGlobals(module, hs, &rg) && rg.arp14 >= 0 &&
            volume == rg.checkpoint[rg.arp14 % rg.checkpoints]) {
            Pair table[kSlots];
            ReadTable(hs, table);
            Pair best;
            if (!BestKart(table, &best)) return false;
            *result = best.progress > rg.arp14;
            return true;
        }
        const char* name = Regroup::VolumeName(module, volume);
        if (name == nullptr || _strnicmp(name, "trigger", 7) != 0) return false;
        auto in_trigger = (char (*)(short, int))(module + OFFSET_HALO1_PF_OBJECT_IN_TRIGGER);
        for (int k = 0; k < count; ++k) {
            int driver = -1, passenger = -1;
            if (!KartSeats(module, karts[k], &driver, &passenger)) continue;
            t_testing = true;
            bool inside = in_trigger(volume, karts[k]) != 0;
            t_testing = false;
            if (!inside) continue;
            t_roll = {Tick(module), ScriptThread(module), karts[k], driver, passenger, false};
            *result = true;
            return true;
        }
        *result = false;
        return true;
    }

    Halo1Entry(entry_list_get, OFFSET_HALO1_PF_SCRIPT_LIST_GET, int, script_list_get, int list, short index) {
        auto original = (script_list_get_t)entry_list_get.m_pOriginal;
        __int64 module = entry_list_get.m_target - entry_list_get.m_offset;
        if (RollActive(module)) {
            if (index == 0) return t_roll.driver;
            if (index == 1) return t_roll.passenger;
            return -1;
        }
        return original(list, index);
    }

    Halo1Entry(entry_test_seat, OFFSET_HALO1_PF_SCRIPT_TEST_SEAT, char, script_test_seat, int vehicle,
               const char* seat, int unit) {
        auto original = (script_test_seat_t)entry_test_seat.m_pOriginal;
        __int64 module = entry_test_seat.m_target - entry_test_seat.m_offset;
        if (RollActive(module) && vehicle == Regroup::Kart(module)) vehicle = t_roll.kart;
        return original(vehicle, seat, unit);
    }

    Halo1Entry(entry_attach, OFFSET_HALO1_PF_SCRIPT_ATTACH, __int64, script_attach, int parent,
               const char* parent_marker, int child, const char* child_marker) {
        auto original = (script_attach_t)entry_attach.m_pOriginal;
        __int64 module = entry_attach.m_target - entry_attach.m_offset;
        if (parent != -1 && child != -1 && Campaign(module) && parent == Regroup::NamedObject(module, "kart14") &&
            child == Regroup::NamedObject(module, "shell")) {
            int karts[kSlots];
            int count = CurrentKarts(module, karts);
            if (count > 0 && parent == karts[0]) {
                int target = LeadingKart(module, karts, count);
                LOG_INFO("[RC] blue shell targets kart {:x}", (unsigned)target);
                parent = target;
            }
        }
        return original(parent, parent_marker, child, child_marker);
    }

    Halo1Entry(entry_effect_on_marker, OFFSET_HALO1_PF_SCRIPT_EFFECT_ON_MARKER, void, script_effect_on_marker,
               int effect, int object, const char* marker) {
        auto original = (script_effect_on_marker_t)entry_effect_on_marker.m_pOriginal;
        __int64 module = entry_effect_on_marker.m_target - entry_effect_on_marker.m_offset;
        if (object != -1 && Campaign(module) && object == Regroup::NamedObject(module, "kart14")) {
            int shell = Regroup::NamedObject(module, "shell");
            auto get = (char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET);
            char* data = shell != -1 ? get(shell, ~0u) : nullptr;
            int attached = data ? *(int*)(data + 216) : -1;
            if (attached != -1 && attached != object) {
                int karts[kSlots];
                int count = CurrentKarts(module, karts);
                for (int k = 1; k < count; ++k) {
                    if (attached == karts[k]) {
                        LOG_INFO("[RC] blue shell effect on kart {:x}", (unsigned)attached);
                        object = attached;
                        break;
                    }
                }
            }
            // The lightning shrinks every player kart, so its flash shows on all of them.
            const char* name = ((const char* (*)(int))(module + OFFSET_HALO1_PF_TAG_GET_NAME))(effect);
            if (entry_feature->Available() && name && _stricmp(name, "kart\\scenery\\zap\\effects\\zap") == 0) {
                int karts[kSlots];
                int count = CurrentKarts(module, karts);
                for (int k = 1; k < count; ++k) original(effect, karts[k], marker);
                if (count > 1) LOG_INFO("[RC] lightning on {} added kart(s)", count - 1);
            }
        }
        original(effect, object, marker);
    }

    Halo1Entry(entry_camera_set, OFFSET_HALO1_PF_CAMERA_SET, char, camera_set, short point, short ticks, int object) {
        auto original = (camera_set_t)entry_camera_set.m_pOriginal;
        __int64 module = entry_camera_set.m_target - entry_camera_set.m_offset;
        if (object != -1 && entry_feature->Available() && Campaign(module)) {
            int karts[kSlots];
            if (CurrentKarts(module, karts) > 0 && object == karts[0]) {
                HsGlobals hs;
                RaceGlobals rg;
                if (ReadHs(module, &hs) && ReadGlobals(module, hs, &rg) && rg.finish) {
                    Pair table[kSlots];
                    ReadTable(hs, table);
                    Pair best;
                    if (BestKart(table, &best) && best.handle != object) {
                        LOG_INFO("[RC] outro camera follows kart {:x} (progress {}) instead of {:x}",
                                 (unsigned)best.handle, best.progress, (unsigned)object);
                        object = best.handle;
                    }
                }
            }
        }
        return original(point, ticks, object);
    }
}
