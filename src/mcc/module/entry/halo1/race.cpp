// Added karts count in Cursed Halo's races: kart14 and each spare keep their own checkpoint progress in the last
// unused entries of the hs globals array, so it stays in lockstep and is saved with checkpoints. The script's test
// of kart14 is answered from the furthest player kart, and the outro camera follows it.
#include "halo1.h"

#include "global/Global.h"

#include <cstring>

namespace Halo1::Entry::Race {
    EntryFeature("Halo CE karts in races", OFFSET_HALO1_PV_HS_GLOBALS, OFFSET_HALO1_PV_SCENARIO,
                 OFFSET_HALO1_PV_GAME_ENGINE, OFFSET_HALO1_PF_OBJECT_IN_TRIGGER, OFFSET_HALO1_PF_CAMERA_SET);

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

    bool Campaign(__int64 module) { return *(void**)(module + OFFSET_HALO1_PV_GAME_ENGINE) == nullptr; }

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

    bool Test(__int64 module, short volume, int object, bool* result) {
        if (!entry_feature->Available() || !Campaign(module)) return false;
        int karts[kSlots];
        if (CurrentKarts(module, karts) == 0 || object != karts[0]) return false;
        HsGlobals hs;
        RaceGlobals rg;
        if (!ReadHs(module, &hs) || !ReadGlobals(module, hs, &rg)) return false;
        if (rg.arp14 < 0 || volume != rg.checkpoint[rg.arp14 % rg.checkpoints]) return false;
        Pair table[kSlots];
        ReadTable(hs, table);
        bool any = false;
        int best = 0;
        for (int i = 0; i < kSlots; ++i) {
            if (table[i].handle == -1) continue;
            if (!any || table[i].progress > best) {
                any = true;
                best = table[i].progress;
            }
        }
        if (!any) return false;
        *result = best > rg.arp14;
        return true;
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
                    int best_handle = -1;
                    int best_progress = 0;
                    for (int i = 0; i < kSlots; ++i) {
                        if (table[i].handle == -1) continue;
                        if (best_handle == -1 || table[i].progress > best_progress) {
                            best_handle = table[i].handle;
                            best_progress = table[i].progress;
                        }
                    }
                    if (best_handle != -1 && best_handle != object) {
                        LOG_INFO("[RC] outro camera follows kart {:x} (progress {}) instead of {:x}",
                                 (unsigned)best_handle, best_progress, (unsigned)object);
                        object = best_handle;
                    }
                }
            }
        }
        return original(point, ticks, object);
    }
}
