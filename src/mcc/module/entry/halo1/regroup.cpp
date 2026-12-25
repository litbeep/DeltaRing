// Halo CE missions with 3-4 players: the maps' scripts know two, (players) 0 and 1, and teleport, seat and freeze only
// those, and a mission has two starting places. What a script does to (players) 1 (the anchor) is done for the players
// after it (the extras) too, and a player who finds both starting places taken spawns beside a teammate. All of it
// runs in the lockstep simulation and decides from simulation state alone, so every machine does the same on the same
// tick; nothing is kept between ticks.
#include "halo1.h"

#include "global/Global.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Halo1::Entry::Regroup {
    EntryFeature("Halo CE missions with 3-4 players", OFFSET_HALO1_PV_PLAYERS, OFFSET_HALO1_PV_GAME_ENGINE,
                 OFFSET_HALO1_PV_SCENARIO, OFFSET_HALO1_PF_OBJECT_GET_ORIGIN, OFFSET_HALO1_PF_OBJECT_TRY_AND_GET,
                 OFFSET_HALO1_PF_OBJECT_TELEPORTED, OFFSET_HALO1_PF_START_LOCATION, OFFSET_HALO1_PF_UNIT_PLACE_AT,
                 OFFSET_HALO1_PF_TRIGGER_CONTAINS, OFFSET_HALO1_PF_COLLISION_RAY, OFFSET_HALO1_PF_TAG_GET,
                 OFFSET_HALO1_PF_PLAYER_MOVE_BESIDE, OFFSET_HALO1_PV_TAG_DATA, OFFSET_HALO1_PV_TAG_DATA_ADDRESS);

    constexpr int kPlayers = 4;

    struct Point {
        float x, y, z;
    };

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

    int Records(__int64 module) {
        int count = 0;
        for (int i = 0; i < kPlayers; ++i) count += Record(module, i) != nullptr;
        return count;
    }

    // (players) lists those with a unit, last record first: the one the scripts call 1, and those after it.
    struct Party {
        int anchor = -1, anchor_index = -1; // unit and record
        int count = 0;                      // extras
        int unit[kPlayers - 2], index[kPlayers - 2];
    };
    Party Extras(__int64 module) {
        Party party;
        if (!Campaign(module)) return party;
        int listed = 0;
        for (int i = kPlayers - 1; i >= 0; --i) {
            int unit = Unit(module, i);
            if (unit == -1) continue;
            if (listed == 1) {
                party.anchor = unit;
                party.anchor_index = i;
            } else if (listed > 1) {
                party.unit[party.count] = unit;
                party.index[party.count++] = i;
            }
            ++listed;
        }
        return party;
    }

    Point Origin(__int64 module, int object) {
        Point at{};
        ((void (*)(int, Point*))(module + OFFSET_HALO1_PF_OBJECT_GET_ORIGIN))(object, &at);
        return at;
    }

    // The vehicle the unit sits in, -1: none.
    int Vehicle(__int64 module, int unit) {
        char* data = ((char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET))(unit, 3);
        return data ? *(int*)(data + 216) : -1;
    }

    bool Ray(__int64 module, Point from, Point vector, int ignore, int* object) {
        alignas(16) char result[256] = {};
        bool hit = ((char (*)(int, Point*, Point*, int, void*))(module + OFFSET_HALO1_PF_COLLISION_RAY))(
                       0x20C3A0, &from, &vector, ignore, result) != 0;
        if (object) *object = *(int*)(result + 0x38);
        return hit;
    }

    char* VehicleData(__int64 module, int object) {
        return ((char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET))(object, 2);
    }

    // Something to stand on that won't drive or fly off.
    bool Ground(__int64 module, Point at, int ignore) {
        int object = -1;
        return Ray(module, {at.x, at.y, at.z + 0.2f}, {0, 0, -1.0f}, ignore, &object) &&
               (object == -1 || VehicleData(module, object) == nullptr);
    }

    // In sight of the anchor, on ground if the anchor is, and in no trigger volume the anchor isn't in, so nobody sets
    // off a script the group hasn't reached. `unit` is who stands at `at`, -1: nobody yet.
    bool GoodSpot(__int64 module, int unit, Point at, int anchor) {
        Point near_ = Origin(module, anchor);
        int object = -1;
        if (Ray(module, {near_.x, near_.y, near_.z + 0.3f}, {at.x - near_.x, at.y - near_.y, at.z - near_.z}, anchor,
                &object) &&
            (unit == -1 || object != unit))
            return false;
        if (!Ground(module, at, unit) && Ground(module, near_, anchor)) return false;
        char* scenario = *(char**)(module + OFFSET_HALO1_PV_SCENARIO);
        int volumes = scenario ? *(int*)(scenario + 0x360) : 0;
        auto contains = (char (*)(short, Point*))(module + OFFSET_HALO1_PF_TRIGGER_CONTAINS);
        for (int i = 0; i < volumes; ++i)
            if (contains((short)i, &at) && !contains((short)i, &near_)) return false;
        return true;
    }

    // The engine's placement: true when a body fits at the point and sees `beside`; unit -1 only tests.
    bool PlaceAt(__int64 module, int unit, int beside, Point at) {
        return ((char (*)(int, int, Point*, __int64, float, char, __int64, char))(
                   module + OFFSET_HALO1_PF_UNIT_PLACE_AT))(unit, beside, &at, 0, 0.0f, 0, 0, 0) != 0;
    }

    // The nearest good spot around the anchor, tested before anything moves; `unit` is put there unless it's -1.
    // `any`: one where a body just fits will do.
    bool FindSpot(__int64 module, int unit, int anchor, Point* spot, bool any = false) {
        constexpr float kAround[8][2] = {{1, 0},  {0.7071f, 0.7071f},   {0, 1},  {-0.7071f, 0.7071f},
                                         {-1, 0}, {-0.7071f, -0.7071f}, {0, -1}, {0.7071f, -0.7071f}};
        Point center = Origin(module, anchor);
        for (float radius : {0.7f, 1.1f, 1.6f})
            for (auto& way : kAround) {
                Point at{center.x + way[0] * radius, center.y + way[1] * radius, center.z + 0.1f};
                if (!PlaceAt(module, -1, anchor, at) || (!any && !GoodSpot(module, unit, at, anchor))) continue;
                if (unit != -1 && !PlaceAt(module, unit, anchor, at)) continue;
                *spot = at;
                return true;
            }
        return false;
    }

    void Log(__int64 module, int index, const char* what, int anchor) {
        int unit = Unit(module, index);
        float distance = -1; // one of them has no body
        auto exists = (char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET);
        if (unit != -1 && exists(anchor, 3)) {
            Point a = Origin(module, unit), b = Origin(module, anchor);
            float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
            distance = std::sqrt(x * x + y * y + z * z);
        }
        LOG_INFO("[RG] player {} {}, {:.2f} from the anchor", index, what, distance);
    }

    thread_local bool t_volume = false; // in volume_teleport_players_not_inside, which moves every player itself

    Halo1Entry(entry_volume, OFFSET_HALO1_PF_SCRIPT_TELEPORT_VOLUME, void, teleport_volume, short volume, short flag) {
        bool before = t_volume;
        t_volume = true;
        ((teleport_volume_t)entry_volume.m_pOriginal)(volume, flag);
        t_volume = before;
    }

    Halo1Entry(entry_teleport, OFFSET_HALO1_PF_SCRIPT_TELEPORT, void, object_teleport, int object, short flag,
               char move) {
        auto original = (object_teleport_t)entry_teleport.m_pOriginal;
        __int64 module = entry_teleport.m_target - entry_teleport.m_offset;
        Party party = Extras(module);
        original(object, flag, move);
        if (!move || t_volume || party.count == 0 || object != party.anchor) return;
        for (int k = 0; k < party.count; ++k) {
            original(party.unit[k], flag, 1);
            ((void (*)(int))(module + OFFSET_HALO1_PF_OBJECT_TELEPORTED))(party.unit[k]);
            int unit = Unit(module, party.index[k]);
            const char* what = "teleported";
            Point spot;
            if (unit != -1 && Unit(module, party.anchor_index) == party.anchor &&
                !GoodSpot(module, unit, Origin(module, unit), party.anchor))
                what = FindSpot(module, unit, party.anchor, &spot) ? "teleported beside the anchor"
                                                                  : "teleported, no good spot";
            Log(module, party.index[k], what, party.anchor);
        }
    }

    // The label of a seat in the vehicle's tag, by name or by index; null: no such seat.
    char* SeatLabel(__int64 module, int vehicle, const char* name, int index = -1) {
        char* data = VehicleData(module, vehicle);
        char* tag = data ? ((char* (*)(int))(module + OFFSET_HALO1_PF_TAG_GET))(*(int*)data) : nullptr;
        if (tag == nullptr || *(int*)(tag + 0x2E8) == 0) return nullptr;
        char* seats = *(char**)(module + OFFSET_HALO1_PV_TAG_DATA) + *(int*)(tag + 0x2E8) -
                      *(__int64*)(module + OFFSET_HALO1_PV_TAG_DATA_ADDRESS);
        for (int i = 0; i < *(int*)(tag + 0x2E4); ++i) { // 0x11C each, label at +4
            char* label = seats + 0x11C * i + 4;
            if (name ? _stricmp(label, name) == 0 : i == index) return label;
        }
        return nullptr;
    }

    struct Seat {
        const char *name, *as;
    };
    constexpr Seat kFront[] = {{"P-riderLF", nullptr}, {"P-riderRF", nullptr}};
    constexpr Seat kBack[] = {{"P-riderLB01", "P-riderLF"}, {"P-riderRB02", "P-riderRF"}, {"P-riderLB02", "P-riderLF"},
                              {"P-riderRB01", "P-riderRF"}, {"P-riderLB", "P-riderLF"},   {"P-riderRB", "P-riderRF"},
                              {"P-riderLM", "P-riderLF"},   {"P-riderRM", "P-riderRF"}};

    // Whoever sits there steers. `label` is the one in the tag, after the seat's flags (4: driver).
    bool IsDriver(const char* label) {
        size_t length = strnlen(label, 32);
        return (*(const unsigned*)(label - 4) & 4) != 0 || (length >= 6 && _strnicmp(label + length - 6, "driver", 6) == 0);
    }

    // The unit sits in one of the back seats, where a player only gets through SeatExtras.
    bool InBack(__int64 module, int unit) {
        int vehicle = Vehicle(module, unit);
        if (vehicle == -1) return false;
        char* data = ((char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET))(unit, 3);
        const char* label = SeatLabel(module, vehicle, nullptr, *(short*)(data + 720));
        for (auto& seat : kBack)
            if (label && _stricmp(label, seat.name) == 0) return true;
        return false;
    }

    // Puts the extras in passenger seats of the pelican the anchor is in: a front one if it's free, else from the
    // back, sides alternating. The game skips taken and unknown seats, and those whose name the unit has no animation
    // for; a player only has the front two's. It looks the animation up as the unit sits down, so for that moment a
    // seat behind carries the front one's name.
    // `before`: the vehicle the anchor was in before the script's call. Only when that call seated the anchor do the extras
    // get seats in something that isn't a pelican; a script may also put others in a vehicle a player already drives.
    void SeatExtras(__int64 module, const Party& party, int vehicle, int before, void* enter) {
        if (enter == nullptr || party.count == 0 || vehicle == -1 || Vehicle(module, party.anchor) != vehicle) return;
        for (int k = 0; k < party.count; ++k) {
            int unit = party.unit[k];
            if (Vehicle(module, unit) == vehicle) continue;
            auto sit = [&](const Seat& seat) {
                char* label = seat.as ? SeatLabel(module, vehicle, seat.name) : nullptr;
                if (seat.as && label == nullptr) return false;
                char name[32];
                if (label) {
                    memcpy(name, label, sizeof name);
                    strcpy_s(label, sizeof name, seat.as);
                }
                ((void (*)(int, int, const char*))enter)(unit, vehicle, seat.as ? seat.as : seat.name);
                if (label) memcpy(label, name, sizeof name);
                return Vehicle(module, unit) == vehicle;
            };
            bool seated = false;
            for (auto& seat : kFront) seated = seated || sit(seat);
            if (HotJoin::Available()) // its hook runs Update, the way out of these
                for (int n = 0; n < 8 && !seated; ++n) seated = sit(kBack[(k + n) % 8]);
            // Not a pelican, such as the warthog a mod's cutscene drives in: any seat a player can sit in but the driver's.
            constexpr int kMostSeats = 32;
            for (int n = 0; n < kMostSeats && !seated && before != vehicle; ++n) {
                const char* label = SeatLabel(module, vehicle, nullptr, n);
                if (label == nullptr) break;
                if (label[0] != 0 && strnlen(label, 32) < 32 && !IsDriver(label)) seated = sit({label, nullptr});
            }
            Log(module, party.index[k], seated ? "seated with the anchor" : "found no seat", party.anchor);
        }
    }

    int AnchorVehicle(__int64 module) {
        int anchor = Extras(module).anchor;
        return anchor == -1 ? -1 : Vehicle(module, anchor);
    }

    Halo1Entry(entry_enter, OFFSET_HALO1_PF_SCRIPT_ENTER_VEHICLE, void, enter_vehicle, int unit, int vehicle,
               const char* seat) {
        __int64 module = entry_enter.m_target - entry_enter.m_offset;
        int before = AnchorVehicle(module);
        ((enter_vehicle_t)entry_enter.m_pOriginal)(unit, vehicle, seat);
        SeatExtras(module, Extras(module), vehicle, before, entry_enter.m_pOriginal);
    }

    Halo1Entry(entry_load, OFFSET_HALO1_PF_SCRIPT_LOAD_VEHICLE, short, load_vehicle, int vehicle, const char* seats,
               int object_list) {
        __int64 module = entry_load.m_target - entry_load.m_offset;
        int before = AnchorVehicle(module);
        short loaded = ((load_vehicle_t)entry_load.m_pOriginal)(vehicle, seats, object_list);
        SeatExtras(module, Extras(module), vehicle, before, entry_enter.m_pOriginal);
        return loaded;
    }

    // The unit is a player's in a back seat, and there's a teammate Update can put it beside: on foot, or in front
    // and about to be.
    bool LeftToUpdate(__int64 module, int unit) {
        bool player = false, teammate = false;
        for (int i = 0; i < kPlayers; ++i) {
            int other = Unit(module, i);
            player = player || other == unit;
            teammate = teammate || (other != -1 && other != unit && !InBack(module, other));
        }
        return unit != -1 && player && teammate && Campaign(module) && InBack(module, unit);
    }

    Halo1Entry(entry_exit, OFFSET_HALO1_PF_SCRIPT_EXIT_VEHICLE, void, exit_vehicle, int unit) {
        auto original = (exit_vehicle_t)entry_exit.m_pOriginal;
        __int64 module = entry_exit.m_target - entry_exit.m_offset;
        Party party = Extras(module);
        int vehicle = party.count > 0 && unit == party.anchor ? Vehicle(module, unit) : -1;
        // after a death on board the script can mean a player in the back
        if (!LeftToUpdate(module, unit)) original(unit);
        if (vehicle == -1) return;
        for (int k = 0; k < party.count; ++k)
            if (Vehicle(module, party.unit[k]) == vehicle && !InBack(module, party.unit[k])) { // those: Update
                original(party.unit[k]);
                Log(module, party.index[k], "left the vehicle", party.anchor);
            }
    }

    // From a back seat a player would step out inside the pelican and be flown off. They stay seated until those the
    // script knows are out, and are put beside one of them.
    void Update(__int64 module) {
        if (!entry_feature->Available() || !Campaign(module)) return;
        for (int i = 0; i < kPlayers; ++i) {
            int unit = Unit(module, i);
            if (unit == -1 || !InBack(module, unit)) continue;
            int vehicle = Vehicle(module, unit), anchor = -1;
            bool riding = false;
            for (int k = 0; k < kPlayers; ++k) {
                int other = Unit(module, k);
                if (k == i || other == -1) continue;
                int in = Vehicle(module, other);
                riding = riding || (in == vehicle && !InBack(module, other));
                if (in == -1) anchor = other;
            }
            if (riding || anchor == -1) continue;
            Point at = Origin(module, anchor), spot;
            int player = *(unsigned short*)Record(module, i) << 16 | i;
            ((bool (*)(int, int, Point*))(module + OFFSET_HALO1_PF_PLAYER_MOVE_BESIDE))(player, anchor, &at);
            if (Vehicle(module, unit) != -1) continue; // again next tick
            if (Unit(module, i) == unit && !GoodSpot(module, unit, Origin(module, unit), anchor))
                FindSpot(module, unit, anchor, &spot);
            Log(module, i, "left the back seat", anchor);
        }
    }

    // Weapons a script hands to the anchor. The same function arms every player who spawns, which must stay theirs alone.
    thread_local bool t_script_equipment = false;

    Halo1Entry(entry_script_equipment, OFFSET_HALO1_PF_SCRIPT_ADD_EQUIPMENT, unsigned*, script_add_equipment, short function,
               unsigned thread, char first, __int64 a4) {
        bool before = t_script_equipment;
        t_script_equipment = true;
        unsigned* result = ((script_add_equipment_t)entry_script_equipment.m_pOriginal)(function, thread, first, a4);
        t_script_equipment = before;
        return result;
    }

    Halo1Entry(entry_equipment, OFFSET_HALO1_PF_ADD_EQUIPMENT, char, add_equipment, int unit, short profile, char reset) {
        auto original = (add_equipment_t)entry_equipment.m_pOriginal;
        __int64 module = entry_equipment.m_target - entry_equipment.m_offset;
        char result = original(unit, profile, reset);
        if (!t_script_equipment || unit == -1) return result;
        Party party = Extras(module);
        if (unit != party.anchor) return result;
        for (int k = 0; k < party.count; ++k) {
            original(party.unit[k], profile, reset);
            Log(module, party.index[k], "equipped", party.anchor);
        }
        return result;
    }

    // A cutscene freezes players it parks. Unfreezing any player unfreezes them all: who the anchor is may have changed.
    Halo1Entry(entry_suspend, OFFSET_HALO1_PF_SCRIPT_SUSPEND, void, unit_suspended, int unit, char on) {
        auto original = (unit_suspended_t)entry_suspend.m_pOriginal;
        __int64 module = entry_suspend.m_target - entry_suspend.m_offset;
        original(unit, on);
        if (!Campaign(module) || unit == -1) return;
        if (on) {
            Party party = Extras(module);
            if (unit != party.anchor) return;
            for (int k = 0; k < party.count; ++k) {
                original(party.unit[k], on);
                Log(module, party.index[k], "frozen", party.anchor);
            }
            return;
        }
        if (Records(module) < 3) return;
        bool player = false;
        for (int i = 0; i < kPlayers; ++i) player = player || Unit(module, i) == unit;
        if (!player) return;
        int anchor = Extras(module).anchor;
        if (anchor == -1) anchor = unit;
        for (int i = 0; i < kPlayers; ++i) {
            int other = Unit(module, i);
            if (other == -1 || other == unit) continue;
            original(other, on);
            Log(module, i, "unfrozen", anchor);
        }
    }

    // A cutscene can drive the players off in something with too few seats, such as the warthog at the start of Cursed
    // Halo's The Maw. As it ends, an extra who is on foot and nowhere near the players the mission knows is put beside the
    // anchor.
    Halo1Entry(entry_cinematic_stop, OFFSET_HALO1_PF_CINEMATIC_STOP, void, cinematic_stop, __int64 a1) {
        ((cinematic_stop_t)entry_cinematic_stop.m_pOriginal)(a1);
        __int64 module = entry_cinematic_stop.m_target - entry_cinematic_stop.m_offset;
        Party party = Extras(module);
        constexpr float kLeftBehind = 30.0f;
        for (int k = 0; k < party.count; ++k) {
            int unit = party.unit[k];
            if (Vehicle(module, unit) != -1) continue;
            Point at = Origin(module, unit), spot;
            bool near_ = false;
            for (int i = 0; i < kPlayers; ++i) {
                int other = Unit(module, i);
                if (other == -1 || std::find(party.unit, party.unit + party.count, other) != party.unit + party.count) continue;
                Point there = Origin(module, other);
                float x = at.x - there.x, y = at.y - there.y, z = at.z - there.z;
                near_ = near_ || x * x + y * y + z * z < kLeftBehind * kLeftBehind;
            }
            if (near_) continue;
            bool moved = FindSpot(module, unit, party.anchor, &spot) || FindSpot(module, unit, party.anchor, &spot, true);
            Log(module, party.index[k], moved ? "caught up after a cutscene" : "left behind by a cutscene, no good spot",
                party.anchor);
        }
    }

    // From StartSpot to Settle, within one spawn.
    thread_local int t_anchor = -1;
    thread_local Point t_spot;

    // `start` is the starting place the game picked, -1: both are taken. One with no teammate anywhere near is one the
    // group has left, or was taken from by the opening script before this player had a body.
    bool StartSpot(__int64 module, int player, int participants, short start, float spot[4]) {
        if (!entry_feature->Available() || !Campaign(module)) return false;
        if ((participants ? participants : Records(module)) < 3) return false;
        constexpr float kNear = 10.0f;
        auto place = [&](short index) {
            return ((float* (*)(short))(module + OFFSET_HALO1_PF_START_LOCATION))(index);
        };
        float* picked = place(start == -1 ? 0 : start); // point, facing
        if (picked == nullptr) return false;
        int index = player & 0xFFFF, mates[kPlayers], count = 0;
        for (int i = 0; i < kPlayers; ++i) {
            int unit = Unit(module, i);
            if (i == index || unit == -1 || Vehicle(module, unit) != -1) continue;
            mates[count++] = i;
            Point at = Origin(module, unit);
            float x = at.x - picked[0], y = at.y - picked[1], z = at.z - picked[2];
            if (start != -1 && x * x + y * y + z * z < kNear * kNear) return false;
        }
        if (count == 0) return false;
        // In a tight place, such as the lifeboat Halo opens in, the first teammate may have no room left around them.
        int beside = -1;
        for (bool any : {false, true})
            for (int k = 0; k < count && beside == -1; ++k)
                if (FindSpot(module, -1, Unit(module, mates[k]), &t_spot, any)) beside = mates[k];
        if (beside == -1) { // the game asks again until there's room
            LOG_INFO("[RG] player {}: no spot beside anybody (starting place {})", index, start);
            return false;
        }
        t_anchor = Unit(module, beside);
        memcpy(spot, &t_spot, sizeof t_spot);
        spot[3] = picked[3];
        LOG_INFO("[RG] player {} spawns beside player {} (starting place {})", index, beside, start);
        return true;
    }
    void Settle(__int64 module, int player) {
        if (!entry_feature->Available()) return;
        int index = player & 0xFFFF;
        int unit = Unit(module, index);
        if (unit == -1) return;
        bool settled = PlaceAt(module, unit, t_anchor, t_spot);
        Log(module, index, settled ? "spawned" : "spawned, not settled", t_anchor);
    }
}
