// Halo CE missions with up to 16 players: the maps' scripts know two, (players) 0 and 1, and teleport, seat and freeze
// only those, and a mission has two starting places. What a script does to (players) 1 (the anchor) is done for the
// players after it (the extras) too, and a player who finds both starting places taken spawns beside a teammate. When
// a dropship fills up, the mod attaches a second one to carry the rest; everybody climbs out of it with an animation, one
// after the other. In The Pillar of Autumn the extras wake up in cryotubes of their own, using the empty wall bays when no
// chamber is left. In kart races, there is a kart for every two extras, and water and lava kill them too. All of it runs in
// the lockstep simulation and decides from simulation state alone, so every machine does the same on the same tick; nothing
// is kept between ticks.
#include "halo1.h"

#include "global/Global.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Halo1::Entry::Regroup {
    EntryFeature("Halo CE missions with 3-4 players", OFFSET_HALO1_PV_PLAYERS, OFFSET_HALO1_PV_GAME_ENGINE,
                 OFFSET_HALO1_PV_SCENARIO, OFFSET_HALO1_PF_OBJECT_GET_ORIGIN, OFFSET_HALO1_PF_OBJECT_TRY_AND_GET,
                 OFFSET_HALO1_PF_OBJECT_TELEPORTED, OFFSET_HALO1_PF_START_LOCATION, OFFSET_HALO1_PF_UNIT_PLACE_AT,
                 OFFSET_HALO1_PF_TRIGGER_CONTAINS, OFFSET_HALO1_PF_OBJECT_IN_TRIGGER, OFFSET_HALO1_PF_COLLISION_RAY,
                 OFFSET_HALO1_PF_TAG_GET,
                 OFFSET_HALO1_PF_PLAYER_MOVE_BESIDE, OFFSET_HALO1_PV_TAG_DATA, OFFSET_HALO1_PV_TAG_DATA_ADDRESS,
                 OFFSET_HALO1_PF_WEAPON_STATE, OFFSET_HALO1_PF_UNIT_TRY_EXIT, OFFSET_HALO1_PV_GAME_TIME,
                 OFFSET_HALO1_PF_ANIMATION_DECODE, OFFSET_HALO1_PF_TAG_ITERATOR_NEXT);

    // Separate gate so a missing offset only turns off kart races.
    ::AlphaRing::Feature kart_feature{"Halo CE kart races",
                                      {OFFSET_HALO1_PV_OBJECTS, OFFSET_HALO1_PV_NAMED_OBJECTS,
                                       OFFSET_HALO1_PF_OBJECT_PLACEMENT_DATA_NEW, OFFSET_HALO1_PF_OBJECT_NEW,
                                       OFFSET_HALO1_PF_OBJECT_SET_POSITION, OFFSET_HALO1_PF_OBJECT_TELEPORTED}};

    // The same for the cryotubes.
    ::AlphaRing::Feature tube_feature{"Halo CE cryotubes for extra players",
                                      {OFFSET_HALO1_PV_OBJECTS, OFFSET_HALO1_PV_NAMED_OBJECTS,
                                       OFFSET_HALO1_PF_OBJECT_PLACEMENT_DATA_NEW, OFFSET_HALO1_PF_OBJECT_NEW,
                                       OFFSET_HALO1_PF_OBJECT_DELETE, OFFSET_HALO1_PF_UNIT_ANIMATE}};

    // And for the second dropship attached when the first one is full.
    ::AlphaRing::Feature wingman_feature{"Halo CE second dropship",
                                         {OFFSET_HALO1_PV_OBJECTS, OFFSET_HALO1_PF_OBJECT_PLACEMENT_DATA_NEW,
                                          OFFSET_HALO1_PF_OBJECT_NEW, OFFSET_HALO1_PF_OBJECT_DELETE,
                                          OFFSET_HALO1_PF_SCRIPT_ATTACH, OFFSET_HALO1_PF_OBJECT_SET_POSITION}};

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

    bool Exists(__int64 module, int index) { return Record(module, index) != nullptr; }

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
        *(int*)(result + 0x38) = -1; // the engine only writes it for an object, not for the ground or a wall
        bool hit = ((char (*)(int, Point*, Point*, int, void*))(module + OFFSET_HALO1_PF_COLLISION_RAY))(
                       0x20C3A0, &from, &vector, ignore, result) != 0;
        if (object) *object = *(int*)(result + 0x38);
        return hit;
    }

    char* VehicleData(__int64 module, int object) {
        return ((char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET))(object, 2);
    }

    // A unit or vehicle directly beneath `at`.
    bool OnBody(__int64 module, Point at, int ignore) {
        int object = -1;
        auto unit_or_vehicle = (char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET);
        return Ray(module, {at.x, at.y, at.z + 0.2f}, {0, 0, -1.0f}, ignore, &object) && object != -1 &&
               unit_or_vehicle(object, 3) != nullptr;
    }

    // Something to stand on that isn't a unit or vehicle, so nobody spawns on another's head or on something moving.
    bool Ground(__int64 module, Point at, int ignore) {
        int object = -1;
        auto unit_or_vehicle = (char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET);
        return Ray(module, {at.x, at.y, at.z + 0.2f}, {0, 0, -1.0f}, ignore, &object) &&
               (object == -1 || unit_or_vehicle(object, 3) == nullptr);
    }

    // In sight of the anchor, on ground if the anchor is (and never on a body), and in no trigger volume the anchor
    // (or `group`, if given) isn't in, so nobody sets off a script the group hasn't reached. `unit` is who stands at
    // `at`, -1: nobody yet.
    bool GoodSpot(__int64 module, int unit, Point at, int anchor, int group = -1) {
        Point near_ = Origin(module, anchor);
        int object = -1;
        if (Ray(module, {near_.x, near_.y, near_.z + 0.3f}, {at.x - near_.x, at.y - near_.y, at.z - near_.z}, anchor,
                &object) &&
            (unit == -1 || object != unit))
            return false;
        if (!Ground(module, at, unit) && (OnBody(module, at, unit) || Ground(module, near_, anchor))) return false;
        char* scenario = *(char**)(module + OFFSET_HALO1_PV_SCENARIO);
        int volumes = scenario ? *(int*)(scenario + 0x360) : 0;
        auto contains = (char (*)(short, Point*))(module + OFFSET_HALO1_PF_TRIGGER_CONTAINS);
        Point group_at = group != -1 && group != anchor ? Origin(module, group) : near_;
        for (int i = 0; i < volumes; ++i)
            if (contains((short)i, &at) &&
                (!contains((short)i, &near_) || (group != -1 && group != anchor && !contains((short)i, &group_at))))
                return false;
        return true;
    }

    // A player other than `unit`, on foot, is too close to `at` (within `elbow` horizontally and 1.0 vertically).
    bool Crowded(__int64 module, int unit, Point at, float elbow = 0.5f) {
        float limit2 = elbow * elbow;
        for (int i = 0; i < kPlayers; ++i) {
            int other = Unit(module, i);
            if (other == -1 || other == unit || Vehicle(module, other) != -1) continue;
            Point there = Origin(module, other);
            float dx = at.x - there.x, dy = at.y - there.y;
            if (dx * dx + dy * dy < limit2 && std::abs(at.z - there.z) < 1.0f) return true;
        }
        return false;
    }

    // The engine's placement: true when a body fits at the point and sees `beside`; unit -1 only tests.
    bool PlaceAt(__int64 module, int unit, int beside, Point at) {
        return ((char (*)(int, int, Point*, __int64, float, char, __int64, char))(
                   module + OFFSET_HALO1_PF_UNIT_PLACE_AT))(unit, beside, &at, 0, 0.0f, 0, 0, 0) != 0;
    }

    // The nearest good spot around the anchor, tested before anything moves; `unit` is put there unless it's -1.
    // `any`: one where a body fits without standing on anybody or overlapping closer than 0.3 will do.
    // `volume`: when set, reject spots outside that trigger volume.
    bool FindSpot(__int64 module, int unit, int anchor, Point* spot, bool any = false, int group = -1,
                  short volume = -1) {
        constexpr float kAround[8][2] = {{1, 0},  {0.7071f, 0.7071f},   {0, 1},  {-0.7071f, 0.7071f},
                                         {-1, 0}, {-0.7071f, -0.7071f}, {0, -1}, {0.7071f, -0.7071f}};
        constexpr float kWide[16][2] = {
            {1, 0},        {0.9239f, 0.3827f},   {0.7071f, 0.7071f},   {0.3827f, 0.9239f},
            {0, 1},        {-0.3827f, 0.9239f},  {-0.7071f, 0.7071f},  {-0.9239f, 0.3827f},
            {-1, 0},       {-0.9239f, -0.3827f}, {-0.7071f, -0.7071f}, {-0.3827f, -0.9239f},
            {0, -1},       {0.3827f, -0.9239f},  {0.7071f, -0.7071f},  {0.9239f, -0.3827f}};
        Point center = Origin(module, anchor);
        auto contains = (char (*)(short, Point*))(module + OFFSET_HALO1_PF_TRIGGER_CONTAINS);
        auto try_spot = [&](Point at) {
            if (volume != -1 && !contains(volume, &at)) return false;
            if (Crowded(module, unit, at, any ? 0.3f : 0.5f)) return false;
            if (!PlaceAt(module, -1, anchor, at)) return false;
            if (any ? OnBody(module, at, unit) : !GoodSpot(module, unit, at, anchor, group)) return false;
            if (unit != -1 && !PlaceAt(module, unit, anchor, at)) return false;
            *spot = at;
            return true;
        };
        for (float radius : {0.7f, 1.1f, 1.6f})
            for (auto& way : kAround)
                if (try_spot({center.x + way[0] * radius, center.y + way[1] * radius, center.z + 0.1f})) return true;
        for (float radius : {2.2f, 2.8f})
            for (auto& way : kWide)
                if (try_spot({center.x + way[0] * radius, center.y + way[1] * radius, center.z + 0.1f})) return true;
        return false;
    }

    // Moves `unit` beside one of `beside[0..count)` inside `volume`, detaching seated units via player_move_beside.
    bool Bring(__int64 module, int unit, const int* beside, int count, short volume) {
        if (!entry_feature->Available() || unit == -1 || count <= 0) return false;
        bool seated = Vehicle(module, unit) != -1;
        int player_index = -1;
        if (seated) {
            for (int i = 0; i < kPlayers; ++i)
                if (Unit(module, i) == unit) {
                    player_index = i;
                    break;
                }
            if (player_index == -1) return false;
        }
        for (bool any : {false, true}) {
            // From the last one brought: around the first ones it's full, and searching there took 0.6 s for 15 players.
            for (int k = count - 1; k >= 0; --k) {
                Point spot;
                if (!seated) {
                    if (!FindSpot(module, unit, beside[k], &spot, any, -1, volume)) continue;
                    ((void (*)(int))(module + OFFSET_HALO1_PF_OBJECT_TELEPORTED))(unit);
                    return true;
                }
                if (!FindSpot(module, -1, beside[k], &spot, any, -1, volume)) continue;
                char* record = Record(module, player_index);
                if (record == nullptr) return false;
                int player = *(unsigned short*)record << 16 | player_index;
                ((bool (*)(int, int, Point*))(module + OFFSET_HALO1_PF_PLAYER_MOVE_BESIDE))(player, beside[k], &spot);
                if (Vehicle(module, unit) != -1) return false;
                if (volume != -1 && !((char (*)(short, int))(module + OFFSET_HALO1_PF_OBJECT_IN_TRIGGER))(volume, unit))
                    FindSpot(module, unit, beside[k], &spot, any, -1, volume);
                ((void (*)(int))(module + OFFSET_HALO1_PF_OBJECT_TELEPORTED))(unit);
                return true;
            }
        }
        return false;
    }

    // Around the anchor first, then around each other player on foot within 8 units of it (record order).
    bool FindSpotNear(__int64 module, int unit, int anchor, Point* spot) {
        if (FindSpot(module, unit, anchor, spot)) return true;
        Point origin = Origin(module, anchor);
        for (int i = 0; i < kPlayers; ++i) {
            int other = Unit(module, i);
            if (other == -1 || other == unit || other == anchor || Vehicle(module, other) != -1) continue;
            Point there = Origin(module, other);
            float x = there.x - origin.x, y = there.y - origin.y, z = there.z - origin.z;
            if (x * x + y * y + z * z > 8.0f * 8.0f) continue;
            if (FindSpot(module, unit, other, spot, false, anchor)) return true;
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
            if (unit != -1 && Unit(module, party.anchor_index) == party.anchor) {
                Point at = Origin(module, unit);
                if (!GoodSpot(module, unit, at, party.anchor) || Crowded(module, unit, at))
                    what = FindSpotNear(module, unit, party.anchor, &spot) ? "teleported beside the anchor"
                                                                           : "teleported, no good spot";
            }
            Log(module, party.index[k], what, party.anchor);
        }
    }

    // A block in a tag, by the address the tag gives; null: empty.
    char* TagBlock(__int64 module, int address) {
        char* base = *(char**)(module + OFFSET_HALO1_PV_TAG_DATA);
        if (base == nullptr || address == 0) return nullptr;
        return base + address - *(__int64*)(module + OFFSET_HALO1_PV_TAG_DATA_ADDRESS);
    }

    // Name of trigger volume `volume` in the scenario, null: out of range or missing.
    const char* VolumeName(__int64 module, short volume) {
        char* scenario = *(char**)(module + OFFSET_HALO1_PV_SCENARIO);
        char* volumes = scenario ? TagBlock(module, *(int*)(scenario + 0x364)) : nullptr;
        int count = scenario ? *(int*)(scenario + 0x360) : 0;
        if (volumes == nullptr || volume < 0 || volume >= count) return nullptr;
        return volumes + 0x60 * volume + 4;
    }

    char* SeatBlock(__int64 module, int vehicle, int* count) {
        char* data = VehicleData(module, vehicle);
        char* tag = data ? ((char* (*)(int))(module + OFFSET_HALO1_PF_TAG_GET))(*(int*)data) : nullptr;
        char* seats = tag ? TagBlock(module, *(int*)(tag + 0x2E8)) : nullptr;
        if (count) *count = seats ? *(int*)(tag + 0x2E4) : 0;
        return seats;
    }

    // The label of a seat in the vehicle's tag, by name or by index; null: no such seat.
    char* SeatLabel(__int64 module, int vehicle, const char* name, int index) {
        int count = 0;
        char* seats = SeatBlock(module, vehicle, &count);
        for (int i = 0; i < count; ++i) { // 0x11C each, label at +4
            char* label = seats + 0x11C * i + 4;
            if (name ? _stricmp(label, name) == 0 : i == index) return label;
        }
        return nullptr;
    }

    int SeatIndex(__int64 module, int vehicle, const char* name) {
        int count = 0;
        char* seats = SeatBlock(module, vehicle, &count);
        for (int i = 0; i < count; ++i)
            if (_stricmp(seats + 0x11C * i + 4, name) == 0) return i;
        return -1;
    }

    constexpr int kNamedObjects = 640;

    int NamedObject(__int64 module, const char* name) {
        char* scenario = *(char**)(module + OFFSET_HALO1_PV_SCENARIO);
        int* handles = *(int**)(module + OFFSET_HALO1_PV_NAMED_OBJECTS);
        if (scenario == nullptr || handles == nullptr) return -1;
        char* names = TagBlock(module, *(int*)(scenario + 0x208));
        if (names == nullptr) return -1;
        int count = (std::min)(*(int*)(scenario + 0x204), kNamedObjects);
        for (int i = 0; i < count; ++i)
            if (_stricmp(names + 36 * i, name) == 0) return handles[i];
        return -1;
    }

    // The race kart the scripts know, only when it has both seats a kart uses.
    int Kart(__int64 module) {
        if (!kart_feature.Available()) return -1;
        int kart = NamedObject(module, "kart14");
        if (kart == -1) return -1;
        if (SeatLabel(module, kart, "WS-driver") == nullptr || SeatLabel(module, kart, "WS-passenger") == nullptr)
            return -1;
        return kart;
    }

    // Calls `visit(handle)` for each live object of a type (1 vehicle, 7 machine) until it returns true.
    template<class Visit>
    void EachObject(__int64 module, unsigned char type, Visit visit) {
        char* objects = *(char**)(module + OFFSET_HALO1_PV_OBJECTS);
        if (objects == nullptr) return;
        int capacity = *(short*)(objects + 32);
        char* entries = objects + *(int*)(objects + 52);
        for (int i = 0; i < capacity; ++i) {
            char* entry = entries + 12 * i;
            unsigned short salt = *(unsigned short*)entry;
            if (salt != 0 && (unsigned char)entry[3] == type && visit((int)((unsigned)salt << 16 | (unsigned)i))) return;
        }
    }

    // The cryotube the scripts put the anchor in. The first two players have cryotube_1 and _2.
    int Tube(__int64 module) {
        if (!tube_feature.Available()) return -1;
        int tube = NamedObject(module, "cryotube_2");
        return tube != -1 && VehicleData(module, tube) && SeatLabel(module, tube, "CT-driver") ? tube : -1;
    }

    // Those the mod made: the same tag, and none of the scripts' names.
    bool SpareTube(__int64 module, int tube, int vehicle) {
        char *a = VehicleData(module, tube), *b = VehicleData(module, vehicle);
        if (a == nullptr || b == nullptr || *(int*)a != *(int*)b) return false;
        for (const char* name : {"cryotube_1", "cryotube_2", "x10_tube"})
            if (NamedObject(module, name) == vehicle) return false;
        return true;
    }

    // The room's other chambers are machines with the tube's model but no seat. The nearest one becomes a tube,
    // one in front of the anchor's tube if there is any: the cutscene shows those. When no chamber is left, an empty
    // wall bay in the cryo room is used instead.
    int SpawnTube(__int64 module, int tube) {
        auto tag_of = (char* (*)(int))(module + OFFSET_HALO1_PF_TAG_GET);
        auto get = (char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET);
        constexpr int kModel = 0x34, kMachine = 7;
        char* tube_data = VehicleData(module, tube);
        int tag = *(int*)tube_data, chamber = -1;
        int model = *(int*)(tag_of(tag) + kModel);
        Point from = Origin(module, tube), facing = *(Point*)(tube_data + 48);
        auto score = [&](Point at) {
            float x = at.x - from.x, y = at.y - from.y, distance = x * x + y * y;
            constexpr float kBehind = 1e6f;
            return x * facing.x + y * facing.y < 0 ? distance + kBehind : distance;
        };
        float nearest = 0;
        EachObject(module, kMachine, [&](int object) {
            char* data = get(object, 1u << kMachine);
            char* its_tag = data ? tag_of(*(int*)data) : nullptr;
            if (its_tag == nullptr || *(int*)(its_tag + kModel) != model) return false;
            bool taken = false; // replaced on this tick: it's gone only at the end
            Point at = Origin(module, object);
            EachObject(module, 1, [&](int vehicle) {
                Point there = Origin(module, vehicle);
                taken = SpareTube(module, tube, vehicle) && std::abs(there.x - at.x) + std::abs(there.y - at.y) < 0.1f;
                return taken;
            });
            float distance = score(at);
            if (!taken && (chamber == -1 || distance < nearest)) {
                chamber = object;
                nearest = distance;
            }
            return false;
        });
        Point spot{}, forward{}, up{0, 0, 1};
        if (chamber != -1) {
            char* data = get(chamber, 1u << kMachine);
            spot = Origin(module, chamber);
            forward = *(Point*)(data + 48);
            up = *(Point*)(data + 60);
        } else {
            // Only where cryotube_2 stands in the stock map and in Cursed Halo.
            if (std::abs(from.x + 56.43f) > 0.3f || std::abs(from.y + 0.4f) > 0.3f) return -1;
            constexpr float kBayX[] = {-53.17f, -54.07f, -54.87f, -55.77f, -56.57f, -57.97f,
                                       -58.77f, -59.67f, -60.47f, -61.37f, -62.17f};
            constexpr float kBayY[2] = {-4.67f, 4.67f};
            bool found = false;
            for (float y : kBayY) {
                Point wall_facing{0, y < 0 ? 1.0f : -1.0f, 0};
                for (float x : kBayX) {
                    Point at{x, y, from.z};
                    bool taken = false;
                    EachObject(module, 1, [&](int vehicle) {
                        char* data = VehicleData(module, vehicle);
                        if (data == nullptr || *(int*)data != tag) return false;
                        Point there = Origin(module, vehicle);
                        taken = std::abs(there.x - at.x) + std::abs(there.y - at.y) < 0.4f;
                        return taken;
                    });
                    if (!taken)
                        EachObject(module, kMachine, [&](int object) {
                            char* data = get(object, 1u << kMachine);
                            char* its_tag = data ? tag_of(*(int*)data) : nullptr;
                            if (its_tag == nullptr || *(int*)(its_tag + kModel) != model) return false;
                            Point there = Origin(module, object);
                            taken = std::abs(there.x - at.x) + std::abs(there.y - at.y) < 0.4f;
                            return taken;
                        });
                    float distance = score(at);
                    if (!taken && (!found || distance < nearest)) {
                        spot = at;
                        forward = wall_facing;
                        nearest = distance;
                        found = true;
                    }
                }
            }
            if (!found) return -1;
        }
        alignas(16) char placement[0x100] = {}; // object_placement_data is 0x8C bytes
        ((void (*)(void*, int, int))(module + OFFSET_HALO1_PF_OBJECT_PLACEMENT_DATA_NEW))(placement, tag, -1);
        *(Point*)(placement + 0x1C) = spot;
        *(Point*)(placement + 0x38) = forward;
        *(Point*)(placement + 0x44) = up;
        int made = ((int (*)(void*))(module + OFFSET_HALO1_PF_OBJECT_NEW))(placement);
        if (made != -1 && chamber != -1) ((void (*)(int))(module + OFFSET_HALO1_PF_OBJECT_DELETE))(chamber);
        return made;
    }

    // The scripts open and close the anchor's tube; the extras' ones do the same.
    Halo1Entry(entry_animate, OFFSET_HALO1_PF_UNIT_ANIMATE, char, unit_animate, int unit, short what) {
        auto original = (unit_animate_t)entry_animate.m_pOriginal;
        __int64 module = entry_animate.m_target - entry_animate.m_offset;
        char result = original(unit, what);
        constexpr short kOpen = 0x25, kClose = 0x26;
        if ((what != kOpen && what != kClose) || !Campaign(module) || Records(module) < 3) return result;
        int tube = Tube(module);
        if (tube == -1 || unit != tube) return result;
        EachObject(module, 1, [&](int vehicle) {
            if (SpareTube(module, tube, vehicle)) original(vehicle, what);
            return false;
        });
        return result;
    }

    constexpr int kMaxKarts = (kPlayers - 1) / 2;

    int WantedKarts(__int64 module) { return (std::min)((Records(module) - 1) / 2, kMaxKarts); }

    // Unnamed vehicles with the same tag as `kart`; no script creates them, so they can only be the spares.
    Karts SpareKarts(__int64 module, int kart) {
        Karts spares;
        char* kart_data = VehicleData(module, kart);
        char* scenario = *(char**)(module + OFFSET_HALO1_PV_SCENARIO);
        int* handles = *(int**)(module + OFFSET_HALO1_PV_NAMED_OBJECTS);
        if (kart_data == nullptr || scenario == nullptr || handles == nullptr) return spares;
        int tag = *(int*)kart_data;
        int name_count = (std::min)(*(int*)(scenario + 0x204), kNamedObjects);
        EachObject(module, 1, [&](int handle) {
            if (handle == kart) return false;
            char* data = VehicleData(module, handle);
            if (data == nullptr || *(int*)data != tag) return false;
            bool named = false;
            for (int n = 0; n < name_count && !named; ++n) named = handles[n] == handle;
            if (named) return false;
            spares.handle[spares.count++] = handle;
            return spares.count == kMaxKarts;
        });
        return spares;
    }

    // A vehicle, or (unless `crowd`) a player other than `ignore`, stands there.
    bool Occupied(__int64 module, Point at, float radius, int ignore, bool crowd = false) {
        float limit2 = radius * radius;
        auto near_ = [&](int object) {
            Point there = Origin(module, object);
            float x = at.x - there.x, y = at.y - there.y, z = at.z - there.z;
            return x * x + y * y + z * z < limit2;
        };
        if (!crowd)
            for (int i = 0; i < kPlayers; ++i) {
                int unit = Unit(module, i);
                if (unit != -1 && unit != ignore && near_(unit)) return true;
            }
        char* objects = *(char**)(module + OFFSET_HALO1_PV_OBJECTS);
        if (objects == nullptr) return false;
        int capacity = *(short*)(objects + 32);
        char* entries = objects + *(int*)(objects + 52);
        for (int i = 0; i < capacity; ++i) {
            char* entry = entries + 12 * i;
            unsigned short salt = *(unsigned short*)entry;
            if (salt == 0 || (unsigned char)entry[3] != 1) continue;
            if (near_((int)((unsigned)salt << 16 | (unsigned)i))) return true;
        }
        return false;
    }

    // A free spot for a kart around `around`, matching its facing.
    bool KartSpot(__int64 module, int around, Point* spot, Point* forward, Point* up, bool crowd = false) {
        char* data = ((char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET))(around, 3);
        if (data == nullptr) return false;
        Point start = Origin(module, around);
        *forward = *(Point*)(data + 48);
        *up = *(Point*)(data + 60);
        Point right{forward->y * up->z - forward->z * up->y, forward->z * up->x - forward->x * up->z,
                    forward->x * up->y - forward->y * up->x};
        constexpr float kCandidates[][2] = {{0.8f, 0.0f},  {0.0f, 1.1f},  {0.8f, 1.1f},  {1.6f, 0.0f},  {0.0f, 2.2f},
                                            {-0.8f, 0.0f}, {-0.8f, 1.1f}, {0.8f, -1.1f}, {0.0f, -1.6f}, {1.6f, 1.1f},
                                            {-1.6f, 0.0f}, {-0.8f, -1.1f}, {0.8f, 2.2f}, {-0.8f, 2.2f}, {0.0f, 3.3f}};
        for (auto& c : kCandidates) {
            Point at{start.x + right.x * c[0] - forward->x * c[1], start.y + right.y * c[0] - forward->y * c[1],
                     start.z};
            // The low ray: the last race's castle has a wall of bumper height beside the grid, and lava behind it.
            bool open = true;
            for (float height : {0.12f, 0.3f})
                open = open && !Ray(module, {start.x, start.y, start.z + height}, {at.x - start.x, at.y - start.y, 0.0f},
                                    around, nullptr);
            for (float side : {-0.3f, 0.3f}) // level ground under every wheel
                for (float along : {-0.4f, 0.4f})
                    open = open && Ray(module, {at.x + right.x * side + forward->x * along,
                                                at.y + right.y * side + forward->y * along, at.z + 0.3f},
                                       {0, 0, -0.7f}, around, nullptr);
            if (!open || !Ground(module, at, around) || Occupied(module, at, 0.7f, around, crowd)) continue;
            *spot = {at.x, at.y, at.z + 0.05f};
            return true;
        }
        return false;
    }

    int SpawnKart(__int64 module, int kart, int around, bool crowd = false) {
        char* kart_data = VehicleData(module, kart);
        Point spot, forward, up;
        if (kart_data == nullptr || !KartSpot(module, around, &spot, &forward, &up, crowd)) return -1;
        alignas(16) char placement[0x100] = {}; // object_placement_data is 0x8C bytes
        ((void (*)(void*, int, int))(module + OFFSET_HALO1_PF_OBJECT_PLACEMENT_DATA_NEW))(placement, *(int*)kart_data,
                                                                                          -1);
        *(Point*)(placement + 0x1C) = spot;
        *(Point*)(placement + 0x38) = forward;
        *(Point*)(placement + 0x44) = up;
        return ((int (*)(void*))(module + OFFSET_HALO1_PF_OBJECT_NEW))(placement);
    }

    // Spawn around kart14 and then each spare in order, avoiding players' bodies first.
    int AddKart(__int64 module, int kart, Karts& spares) {
        if (spares.count >= kMaxKarts) return -1;
        for (bool crowd : {false, true}) {
            int made = SpawnKart(module, kart, kart, crowd);
            for (int s = 0; s < spares.count && made == -1; ++s)
                made = SpawnKart(module, kart, spares.handle[s], crowd);
            if (made != -1) {
                spares.handle[spares.count++] = made;
                return made;
            }
        }
        return -1;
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

    bool IsPelican(__int64 module, int vehicle) { return SeatLabel(module, vehicle, "P-riderLF") != nullptr; }

    // For a wingman pelican attached to its leader, the leader; otherwise the vehicle itself (-1 for -1).
    int Leader(__int64 module, int vehicle) {
        if (vehicle == -1) return -1;
        char* data = VehicleData(module, vehicle);
        int parent = data ? *(int*)(data + 216) : -1;
        char* parent_data = parent != -1 ? VehicleData(module, parent) : nullptr;
        if (parent_data && *(int*)parent_data == *(int*)data && IsPelican(module, parent)) return parent;
        return vehicle;
    }

    int Wingman(__int64 module, int vehicle) {
        int found = -1;
        EachObject(module, 1, [&](int handle) {
            if (handle != vehicle && Leader(module, handle) == vehicle) {
                found = handle;
                return true;
            }
            return false;
        });
        return found;
    }

    // Attaches a second pelican behind and above `vehicle`; it follows the parent and is deleted with it.
    int SpawnWingman(__int64 module, int vehicle) {
        if (!wingman_feature.Available()) return -1;
        char* data = VehicleData(module, vehicle);
        if (data == nullptr) return -1;
        constexpr Point kWingman{-9.0f, 0.0f, 3.0f};
        Point at = Origin(module, vehicle);
        alignas(16) char placement[0x100] = {}; // object_placement_data is 0x8C bytes
        ((void (*)(void*, int, int))(module + OFFSET_HALO1_PF_OBJECT_PLACEMENT_DATA_NEW))(placement, *(int*)data, -1);
        *(Point*)(placement + 0x1C) = {at.x + kWingman.x, at.y + kWingman.y, at.z + kWingman.z};
        *(Point*)(placement + 0x38) = *(Point*)(data + 48);
        *(Point*)(placement + 0x44) = *(Point*)(data + 60);
        int made = ((int (*)(void*))(module + OFFSET_HALO1_PF_OBJECT_NEW))(placement);
        if (made == -1) return -1;
        ((__int64 (*)(int, const char*, int, const char*))(module + OFFSET_HALO1_PF_SCRIPT_ATTACH))(vehicle, "", made,
                                                                                                  "");
        Point local = kWingman, forward{1, 0, 0}, up{0, 0, 1};
        ((void (*)(int, Point*, Point*, Point*))(module + OFFSET_HALO1_PF_OBJECT_SET_POSITION))(made, &local, &forward,
                                                                                                &up);
        char* made_data = VehicleData(module, made);
        if (made_data == nullptr || *(int*)(made_data + 216) != vehicle) {
            ((void (*)(int))(module + OFFSET_HALO1_PF_OBJECT_DELETE))(made);
            return -1;
        }
        *(unsigned*)(made_data + 468) |= 0x2000; // players cannot climb in by themselves
        return made;
    }

    // On the way out of a seat: the body stays attached until the animation's last frame.
    bool Leaving(__int64 module, int unit) {
        char* data = ((char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET))(unit, 3);
        return data && *(int*)(data + 216) != -1 && (unsigned char)data[643] == 27;
    }

    // The unit sits in one of the back seats, or anywhere in an added pelican, where a player only gets through
    // SeatExtras.
    bool InBack(__int64 module, int unit) {
        int vehicle = Vehicle(module, unit);
        if (vehicle == -1) return false;
        if (Leader(module, vehicle) != vehicle) return true;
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
        Karts spares;
        if (Records(module) >= 3 && kart_feature.Available()) {
            int kart = Kart(module);
            if (vehicle == kart) {
                spares = SpareKarts(module, kart);
                int wanted = WantedKarts(module);
                while (spares.count < wanted && AddKart(module, kart, spares) != -1) {}
            }
        }
        int tube = Records(module) >= 3 ? Tube(module) : -1;
        for (int k = 0; k < party.count; ++k) {
            int unit = party.unit[k];
            int in = Vehicle(module, unit);
            if (vehicle == tube) {
                if (in != -1) continue;
                int own = SpawnTube(module, tube);
                if (own != -1) ((void (*)(int, int, const char*))enter)(unit, own, "CT-driver");
                Log(module, party.index[k], Vehicle(module, unit) != -1 ? "seated in a cryotube" : "found no cryotube",
                    party.anchor);
                continue;
            }
            bool in_spare = false;
            for (int s = 0; s < spares.count && !in_spare; ++s) in_spare = in == spares.handle[s];
            if (in == vehicle || in_spare || Leader(module, in) == vehicle) continue;
            if (spares.count > 0) {
                bool seated = false;
                for (int s = 0; s < spares.count && !seated; ++s) {
                    int spare = spares.handle[s];
                    ((void (*)(int, int, const char*))enter)(unit, spare, "WS-driver");
                    if (Vehicle(module, unit) != spare)
                        ((void (*)(int, int, const char*))enter)(unit, spare, "WS-passenger");
                    seated = Vehicle(module, unit) == spare;
                }
                if (seated) {
                    Log(module, party.index[k], "seated in a spare kart", party.anchor);
                    continue;
                }
            }
            auto sit = [&](int target, const Seat& seat) {
                char* label = seat.as ? SeatLabel(module, target, seat.name) : nullptr;
                if (seat.as && label == nullptr) return false;
                char name[32];
                if (label) {
                    memcpy(name, label, sizeof name);
                    strcpy_s(label, sizeof name, seat.as);
                }
                ((void (*)(int, int, const char*))enter)(unit, target, seat.as ? seat.as : seat.name);
                if (label) memcpy(label, name, sizeof name);
                return Vehicle(module, unit) == target;
            };
            bool seated = false, in_second = false;
            for (auto& seat : kFront) seated = seated || sit(vehicle, seat);
            if (HotJoin::Available()) // its hook runs Update, the way out of these
                for (int n = 0; n < 8 && !seated; ++n) seated = sit(vehicle, kBack[(k + n) % 8]);
            if (!seated && Records(module) >= 3 && IsPelican(module, vehicle) && HotJoin::Available()) {
                int second = Wingman(module, vehicle);
                if (second == -1) second = SpawnWingman(module, vehicle);
                if (second != -1) {
                    for (auto& seat : kFront) in_second = in_second || sit(second, seat);
                    for (int n = 0; n < 8 && !in_second; ++n) in_second = sit(second, kBack[(k + n) % 8]);
                    seated = in_second;
                }
            }
            // Not a pelican, such as the warthog a mod's cutscene drives in: any seat a player can sit in but the driver's.
            constexpr int kMostSeats = 32;
            for (int n = 0; n < kMostSeats && !seated && before != vehicle; ++n) {
                const char* label = SeatLabel(module, vehicle, nullptr, n);
                if (label == nullptr) break;
                if (label[0] != 0 && strnlen(label, 32) < 32 && !IsDriver(label))
                    seated = sit(vehicle, {label, nullptr});
            }
            Log(module, party.index[k],
                in_second ? "seated in a second dropship" : (seated ? "seated with the anchor" : "found no seat"),
                party.anchor);
        }
    }

    // In a back seat no weapon counts as usable, for want of an animation. When the one in hand is empty (Cursed Halo's
    // fists always are), the HUD looks for another to swap to, gets none and asks for its state all the same: the game
    // crashed. None has an empty state.
    Halo1Entry(entry_weapon_state, OFFSET_HALO1_PF_WEAPON_STATE, void, weapon_state, int weapon, void* state) {
        if (weapon == -1)
            memset(state, 0, 32);
        else
            ((weapon_state_t)entry_weapon_state.m_pOriginal)(weapon, state);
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

    // The marines have animations for sitting in every seat and climbing out of it, players only for the front two. A
    // marine's skeleton is a player's with one more bone, so a player can play the marines' too: see decode_animation.
    constexpr unsigned kMarineSkeleton = 0x9F34D329, kPlayerSkeleton = 0x6CFA6498; // checksums, stock and Cursed Halo
    constexpr int kMarineBones = 20, kPlayerBones = 19, kPonytail = 16;

    bool ForMarines(const char* animation) {
        return *(const unsigned*)(animation + 40) == kMarineSkeleton && *(const short*)(animation + 44) == kMarineBones;
    }

    // Runs for everything that moves, on several threads. The bones turn as the marine's do and keep the player's lengths;
    // only the first one, which carries the body, moves.
    Halo1Entry(entry_decode, OFFSET_HALO1_PF_ANIMATION_DECODE, __int64, decode_animation, char* model, char* animation,
               unsigned short frame, void* pose) {
        auto original = (decode_animation_t)entry_decode.m_pOriginal;
        __int64 result = original(model, animation, frame, pose);
        if (model == nullptr || !ForMarines(animation) || *(int*)(model + 184) != kPlayerBones ||
            *(unsigned*)(model + 4) != kPlayerSkeleton)
            return result;
        struct Bone {
            float rotation[4];
            Point at;
            float scale;
        };
        alignas(16) Bone marine[64];
        original(nullptr, animation, frame, marine);
        auto bones = (Bone*)pose; // holds the resting pose
        for (int i = 0; i < kPlayerBones; ++i)
            memcpy(bones[i].rotation, marine[i < kPonytail ? i : i + 1].rotation, sizeof bones[i].rotation);
        bones[0].at = marine[0].at;
        return result;
    }

    // The marines' animation for sitting in the seat with that label, or for climbing out of it.
    bool MarineAnimation(__int64 module, const char* seat, bool out, int* graph, short* index) {
        struct {
            unsigned __int64 reserved0 = 0;
            unsigned short reserved1 = 0;
            int current = -1;
            unsigned group = 0x616E7472; // antr
            unsigned reserved2[3] = {};
        } tags;
        for (int tag; (tag = ((int (*)(void*))(module + OFFSET_HALO1_PF_TAG_ITERATOR_NEXT))(&tags)) != -1;) {
            char* data = ((char* (*)(int))(module + OFFSET_HALO1_PF_TAG_GET))(tag);
            char* seats = data ? TagBlock(module, *(int*)(data + 16)) : nullptr;
            char* animations = data ? TagBlock(module, *(int*)(data + 120)) : nullptr;
            if (seats == nullptr || animations == nullptr) continue;
            for (int i = 0; i < *(int*)(data + 12); ++i) {
                char* entry = seats + 100 * i;
                if (_stricmp(entry, seat) != 0) continue;
                // a seat lists its own animations, the 8th for getting out, and per weapon those with it, idle first
                char* weapon = *(int*)(entry + 88) > 0 ? TagBlock(module, *(int*)(entry + 92)) : nullptr;
                int at = out ? 8 : 0, count = out ? *(int*)(entry + 64) : weapon ? *(int*)(weapon + 152) : 0;
                char* list = at < count ? TagBlock(module, *(int*)(out ? entry + 68 : weapon + 156)) : nullptr;
                short found = list ? ((short*)list)[at] : -1;
                if (found < 0 || found >= *(int*)(data + 116) || !ForMarines(animations + 180 * found)) continue;
                *graph = tag;
                *index = found;
                return true;
            }
        }
        return false;
    }

    void Play(char* unit, int graph, short animation) {
        *(int*)(unit + 136) = graph;
        *(short*)(unit + 140) = animation;
        *(short*)(unit + 142) = 0; // frame
    }

    // Those in the back would stand in the air, in the pose of the front seat whose name theirs had as they got in.
    void SitDown(__int64 module) {
        auto get = (char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET);
        for (int i = 0; i < kPlayers; ++i) {
            int unit = Unit(module, i), graph = -1;
            short animation = -1;
            if (unit == -1 || !InBack(module, unit)) continue;
            char* data = get(unit, 3);
            constexpr unsigned char kGettingIn = 26, kGettingOut = 27;
            if ((unsigned char)data[643] == kGettingIn || (unsigned char)data[643] == kGettingOut) continue;
            const char* seat = SeatLabel(module, Vehicle(module, unit), nullptr, *(short*)(data + 720));
            if (seat == nullptr || _stricmp(seat, kFront[0].name) == 0 || _stricmp(seat, kFront[1].name) == 0) continue;
            char* playing = *(int*)(data + 136) != -1
                                ? ((char* (*)(int))(module + OFFSET_HALO1_PF_TAG_GET))(*(int*)(data + 136)) : nullptr;
            char* animations = playing ? TagBlock(module, *(int*)(playing + 120)) : nullptr;
            short now = *(short*)(data + 140);
            if (animations && now >= 0 && ForMarines(animations + 180 * now)) continue;
            if (MarineAnimation(module, seat, false, &graph, &animation)) Play(data, graph, animation);
        }
    }

    typedef char (*try_exit_t)(...); // the hook below declares the same

    enum class Step { kBusy, kOut, kFailed };

    // Seats the unit anew in a front seat, and out it goes from there. The game seats nobody in a taken seat, so whoever is
    // still climbing out of this one counts as sitting elsewhere for that moment.
    Step OutInFront(__int64 module, int unit, int leader, const char* seat, try_exit_t exit) {
        constexpr int kGap = 8; // frames
        int index = SeatIndex(module, leader, seat), spare = SeatIndex(module, leader, "P-riderRB");
        char* leader_data = VehicleData(module, leader);
        if (index == -1 || spare == -1 || leader_data == nullptr) return Step::kFailed;
        auto get = (char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET);
        int busy[8], count = 0, attached = -1;
        for (int object = *(int*)(leader_data + 212); object != -1;) {
            char* any = get(object, ~0u);
            if (any == nullptr) break;
            int next = *(int*)(any + 208);
            char* biped = get(object, 1);
            if (Leader(module, object) == leader) attached = object;
            if (biped && *(short*)(biped + 720) == index) {
                if ((unsigned char)biped[643] != 27 || *(short*)(biped + 142) < kGap) return Step::kBusy;
                if (count == 8) return Step::kFailed;
                busy[count++] = object;
            }
            object = next;
        }
        for (int k = 0; k < count; ++k) *(short*)(get(busy[k], 1) + 720) = (short)spare;
        // Nor in a vehicle with an enemy on board, which the added pelican, attached to this one, may count as.
        char *added = VehicleData(module, attached), *own = get(unit, 3);
        short team = added ? *(short*)(added + 116) : -1;
        if (added && own) *(short*)(added + 116) = *(short*)(own + 116);
        ((enter_vehicle_t)entry_enter.m_pOriginal)(unit, leader, seat);
        for (int k = 0; k < count; ++k) {
            char* data = get(busy[k], 1);
            if (data) *(short*)(data + 720) = (short)index;
        }
        added = VehicleData(module, attached);
        if (added) *(short*)(added + 116) = team;
        char* data = get(unit, 3);
        if (data == nullptr || *(int*)(data + 216) != leader || *(short*)(data + 720) != index) return Step::kFailed;
        *(short*)(data + 146) = 0; // no gliding over from the old seat, which can be in the added pelican
        // nobody can get out while getting in, which is what the unit is doing now
        data[643] = (char)0xFF;
        return exit(unit, 0) != 0 ? Step::kOut : Step::kFailed;
    }

    // Out of the seat the unit is in, or, from the added pelican and where there is no animation for that, of a front one.
    Step ClimbOut(__int64 module, int unit, try_exit_t exit) {
        int vehicle = Vehicle(module, unit), leader = Leader(module, vehicle), graph = -1;
        short animation = -1;
        auto get = (char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET);
        const char* seat = SeatLabel(module, vehicle, nullptr, *(short*)(get(unit, 3) + 720));
        if (seat == nullptr) return Step::kFailed;
        if (vehicle == leader && MarineAnimation(module, seat, true, &graph, &animation)) {
            if (!exit(unit, 0)) return Step::kFailed;
            Play(get(unit, 3), graph, animation);
            return Step::kOut;
        }
        Step left = OutInFront(module, unit, leader, "P-riderLF", exit);
        if (left == Step::kOut) return left;
        Step right = OutInFront(module, unit, leader, "P-riderRF", exit);
        return right == Step::kFailed ? left : right;
    }

    // Every way out that plays an animation: unit_exit_vehicle (after a death on board the script can mean a player in the
    // back), vehicle_unload and the button. Those in the back wait for their turn in Update, unless nobody is in front.
    Halo1Entry(entry_try_exit, OFFSET_HALO1_PF_UNIT_TRY_EXIT, char, try_exit, int unit, char force) {
        auto original = (try_exit_t)entry_try_exit.m_pOriginal;
        __int64 module = entry_try_exit.m_target - entry_try_exit.m_offset;
        if (LeftToUpdate(module, unit)) return 0;
        bool player = false;
        for (int i = 0; i < kPlayers; ++i) player = player || (unit != -1 && Unit(module, i) == unit);
        if (player && Campaign(module) && InBack(module, unit) && !Leaving(module, unit))
            return ClimbOut(module, unit, original) == Step::kOut;
        return original(unit, force);
    }

    Halo1Entry(entry_exit, OFFSET_HALO1_PF_SCRIPT_EXIT_VEHICLE, void, exit_vehicle, int unit) {
        auto original = (exit_vehicle_t)entry_exit.m_pOriginal;
        __int64 module = entry_exit.m_target - entry_exit.m_offset;
        Party party = Extras(module);
        int vehicle = party.count > 0 && unit == party.anchor ? Vehicle(module, unit) : -1;
        // after a death on board the script can mean a player in the back; entry_try_exit holds those back
        original(unit);
        if (vehicle == -1) return;
        int tube = Tube(module);
        for (int k = 0; k < party.count; ++k) {
            int in = Vehicle(module, party.unit[k]);
            bool same = in == vehicle && !InBack(module, party.unit[k]); // those in the back: Update
            if (!same && !(vehicle == tube && in != -1 && SpareTube(module, tube, in))) continue;
            original(party.unit[k]);
            Log(module, party.index[k], "left the vehicle", party.anchor);
        }
    }

    // When the unit in the back gets its turn: front to back, then the added pelican.
    int Turn(__int64 module, int unit, int index) {
        constexpr const char* kOrder[] = {"P-riderRM",   "P-riderLM",   "P-riderRB",   "P-riderLB",
                                          "P-riderRB01", "P-riderLB01", "P-riderRB02", "P-riderLB02"};
        int vehicle = Vehicle(module, unit);
        if (Leader(module, vehicle) != vehicle) return 100 + index;
        char* data = ((char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET))(unit, 3);
        const char* label = SeatLabel(module, vehicle, nullptr, *(short*)(data + 720));
        for (int i = 0; i < 8; ++i)
            if (label && _stricmp(label, kOrder[i]) == 0) return i;
        return 50 + index;
    }

    // Those in the back stay seated until those in front, whom the script knows, are out or on their way. Then they follow
    // one by one, as the marines do. Whoever is still seated when the pelican flies off is put beside a teammate.
    void FileOut(__int64 module) {
        constexpr float kUnderWay = 0.1f; // units a tick; one still settling in does 0.05
        constexpr int kGap = 5;            // frames; the shortest stop, Assault on the Control Room, is 90 ticks
        auto get = (char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET);
        for (int i = 0; i < kPlayers; ++i) {
            int unit = Unit(module, i);
            if (unit == -1 || !InBack(module, unit) || Leaving(module, unit)) continue;
            int leader = Leader(module, Vehicle(module, unit)), anchor = -1, leaving = -1;
            int turn = Turn(module, unit, i);
            bool riding = false, wait = false;
            for (int k = 0; k < kPlayers; ++k) {
                int other = Unit(module, k);
                if (k == i || other == -1) continue;
                int in = Vehicle(module, other);
                if (in == -1) anchor = other;
                if (in == -1 || Leader(module, in) != leader) continue;
                if (Leaving(module, other)) {
                    leaving = other;
                    wait = wait || *(short*)(get(other, 3) + 142) < kGap;
                } else if (InBack(module, other)) {
                    wait = wait || Turn(module, other, k) < turn;
                } else {
                    riding = true;
                }
            }
            if (riding || (leaving == -1 && anchor == -1)) continue;
            Point speed = *(Point*)(VehicleData(module, leader) + 36);
            if (speed.x * speed.x + speed.y * speed.y + speed.z * speed.z < kUnderWay * kUnderWay) {
                if (wait) continue;
                Step step = ClimbOut(module, unit, (try_exit_t)entry_try_exit.m_pOriginal);
                if (step == Step::kOut) Log(module, i, "climbs out", leaving != -1 ? leaving : anchor);
                if (step != Step::kFailed) continue;
            }
            if (anchor == -1) continue;
            Point at = Origin(module, anchor), spot;
            int player = *(unsigned short*)Record(module, i) << 16 | i;
            ((bool (*)(int, int, Point*))(module + OFFSET_HALO1_PF_PLAYER_MOVE_BESIDE))(player, anchor, &at);
            if (Vehicle(module, unit) != -1) continue; // again next tick
            if (Unit(module, i) == unit) {
                Point landed = Origin(module, unit);
                if (!GoodSpot(module, unit, landed, anchor) || Crowded(module, unit, landed))
                    FindSpotNear(module, unit, anchor, &spot);
            }
            Log(module, i, "left the back seat", anchor);
        }
    }

    // The pelican at least three players sit in or climbed out of, `unit` last of all `ticks` ago; -1: none.
    int LeftPelican(__int64 module, int unit, int* ticks) {
        auto get = (char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET);
        char *data = get(unit, 3), *time = *(char**)(module + OFFSET_HALO1_PV_GAME_TIME);
        int last = data ? *(int*)(data + 784) : -1, count = 0; // the vehicle left last, and when
        if (last == -1 || time == nullptr || VehicleData(module, last) == nullptr || !IsPelican(module, last)) return -1;
        *ticks = *(int*)(time + 12) - *(int*)(data + 788);
        for (int i = 0; i < kPlayers; ++i) {
            char* other = Unit(module, i) != -1 ? get(Unit(module, i), 3) : nullptr;
            count += other && (*(int*)(other + 216) != -1 ? Leader(module, *(int*)(other + 216)) : *(int*)(other + 784)) == last;
        }
        return count >= 3 ? last : -1;
    }

    constexpr int kLongestWalk = 70; // ticks

    // Everybody lands on the same spot. Whoever has just done so and doesn't touch the stick takes some steps away from the
    // pelican, each in another direction, as the scripts have the marines do.
    void Walk(__int64 module) {
        if (!entry_feature->Available() || !Campaign(module) || Records(module) < 3) return;
        for (int i = 0; i < kPlayers; ++i) {
            int unit = Unit(module, i), ticks = 0;
            if (unit == -1 || Vehicle(module, unit) != -1) continue;
            int pelican = LeftPelican(module, unit, &ticks);
            if (pelican == -1 || ticks < 0 || ticks >= kLongestWalk) continue;
            Point at = Origin(module, unit);
            if (ticks > 18 + i % 3 * 8 && !Crowded(module, unit, at)) continue; // further only to get clear of the others
            char* data = ((char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET))(unit, 3);
            Point *stick = (Point*)(data + 600), aim = *(Point*)(data + 516); // ahead, left, up; as seen along the aim
            if (stick->x != 0 || stick->y != 0) continue;
            Point back = *(Point*)(VehicleData(module, pelican) + 48); // the way out is behind
            float length = std::sqrt(aim.x * aim.x + aim.y * aim.y);
            if (length < 0.01f) continue;
            float turn = (float)(i * 7 % kPlayers) / (kPlayers - 1) * 2.4f - 1.2f; // radians
            float way = std::atan2(-back.y, -back.x) + turn;
            constexpr float kStep = 0.6f;
            Point ahead{};
            bool open = false;
            for (float aside : {0.0f, 0.5f, -0.5f, 1.0f, -1.0f, 1.5f, -1.5f}) {
                ahead = {std::cos(way + aside), std::sin(way + aside), 0};
                open = !Ray(module, {at.x, at.y, at.z + 0.3f}, {ahead.x * kStep, ahead.y * kStep, 0}, unit, nullptr) &&
                       Ground(module, {at.x + ahead.x * kStep, at.y + ahead.y * kStep, at.z}, unit);
                if (open) break;
            }
            if (!open) continue;
            stick->x = (ahead.x * aim.x + ahead.y * aim.y) / length;
            stick->y = (ahead.y * aim.x - ahead.x * aim.y) / length;
        }
    }

    // Who still stands in somebody afterwards is put beside them.
    void MakeRoom(__int64 module) {
        if (Records(module) < 3) return;
        for (int i = 0; i < kPlayers; ++i) {
            int unit = Unit(module, i), ticks = 0;
            if (unit == -1 || Vehicle(module, unit) != -1) continue;
            if (LeftPelican(module, unit, &ticks) == -1 || ticks != kLongestWalk) continue;
            Point at = Origin(module, unit), spot;
            for (int k = 0; k < kPlayers; ++k) {
                int other = Unit(module, k);
                if (other == -1 || other == unit || Vehicle(module, other) != -1) continue;
                Point there = Origin(module, other);
                if (std::abs(at.z - there.z) > 1.0f || std::hypot(at.x - there.x, at.y - there.y) > 0.3f) continue;
                if (FindSpotNear(module, unit, other, &spot)) Log(module, i, "makes room", other);
                break;
            }
        }
    }

    void Update(__int64 module) {
        if (!entry_feature->Available() || !Campaign(module)) return;
        SitDown(module);
        FileOut(module);
        MakeRoom(module);
        if (!kart_feature.Available() || Records(module) < 3) return;
        int kart = Kart(module);
        if (kart == -1) return;
        // Spare karts: a free one serves two players on foot within 15 units; bring or make one for unserved pairs.
        Karts spares = SpareKarts(module, kart);
        int wanted = WantedKarts(module);
        bool free[kMaxKarts] = {};
        bool moved[kMaxKarts] = {};
        int served[kMaxKarts] = {};
        Point spare_at[kMaxKarts] = {};
        for (int s = 0; s < spares.count; ++s) {
            free[s] = true;
            for (int i = 0; i < kPlayers && free[s]; ++i) {
                int unit = Unit(module, i);
                if (unit != -1 && Vehicle(module, unit) == spares.handle[s]) free[s] = false;
            }
            spare_at[s] = Origin(module, spares.handle[s]);
        }
        int foot[kPlayers], foot_index[kPlayers], foot_count = 0;
        bool claimed[kPlayers] = {};
        for (int i = 0; i < kPlayers; ++i) {
            int unit = Unit(module, i);
            if (unit == -1 || Vehicle(module, unit) != -1) continue;
            foot[foot_count] = unit;
            foot_index[foot_count++] = i;
        }
        auto near15 = [](Point a, Point b) {
            float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
            return x * x + y * y + z * z < 15.0f * 15.0f;
        };
        for (int f = 0; f < foot_count; ++f) {
            Point at = Origin(module, foot[f]);
            for (int s = 0; s < spares.count; ++s) {
                if (free[s] && served[s] < 2 && near15(at, spare_at[s])) {
                    ++served[s];
                    claimed[f] = true;
                    break;
                }
            }
        }
        for (int f = 0; f < foot_count; ++f) {
            if (claimed[f]) continue;
            int unit = foot[f], index = foot_index[f];
            Point at = Origin(module, unit);
            for (int s = 0; s < spares.count && !claimed[f]; ++s) {
                if (moved[s] && served[s] < 2 && near15(at, spare_at[s])) {
                    ++served[s];
                    claimed[f] = true;
                }
            }
            if (claimed[f]) continue;
            int pick = -1;
            for (int s = 0; s < spares.count && pick == -1; ++s)
                if (free[s] && served[s] == 0) pick = s;
            if (pick != -1) {
                Point spot, forward, up;
                if (KartSpot(module, unit, &spot, &forward, &up)) {
                    ((void (*)(int, Point*, Point*, Point*))(module + OFFSET_HALO1_PF_OBJECT_SET_POSITION))(
                        spares.handle[pick], &spot, &forward, &up);
                    ((void (*)(int))(module + OFFSET_HALO1_PF_OBJECT_TELEPORTED))(spares.handle[pick]);
                    Race::Forget(module, spares.handle[pick]);
                    moved[pick] = true;
                    served[pick] = 1;
                    spare_at[pick] = Origin(module, spares.handle[pick]);
                    claimed[f] = true;
                    Log(module, index, "got the spare kart", unit);
                }
            } else if (spares.count < wanted) {
                int made = SpawnKart(module, kart, unit);
                if (made != -1) {
                    int s = spares.count++;
                    spares.handle[s] = made;
                    free[s] = true;
                    moved[s] = true;
                    served[s] = 1;
                    spare_at[s] = Origin(module, made);
                    claimed[f] = true;
                    Log(module, index, "got a spare kart", unit);
                }
            }
        }
        // The race scripts kill (players) 0 and 1 in the water or lava, once each. Here it's everybody, every time.
        char* scenario = *(char**)(module + OFFSET_HALO1_PV_SCENARIO);
        char* volumes = scenario ? TagBlock(module, *(int*)(scenario + 0x364)) : nullptr;
        int volume_count = scenario ? *(int*)(scenario + 0x360) : 0;
        if (volumes == nullptr || volume_count <= 0) return;
        auto contains = (char (*)(short, Point*))(module + OFFSET_HALO1_PF_TRIGGER_CONTAINS);
        for (int i = 0; i < kPlayers; ++i) {
            int unit = Unit(module, i);
            char* data = unit == -1 ? nullptr : ((char* (*)(int, unsigned))(module + OFFSET_HALO1_PF_OBJECT_TRY_AND_GET))(unit, 3);
            if (data == nullptr || (*(unsigned short*)(data + 194) & 0x20) != 0) continue;
            Point at = Origin(module, unit);
            for (int v = 0; v < volume_count; ++v) {
                const char* name = VolumeName(module, (short)v);
                if (name == nullptr || (_stricmp(name, "water") != 0 && _stricmp(name, "lava") != 0)) continue;
                if (contains((short)v, &at)) {
                    *(unsigned short*)(data + 194) |= 0x20;
                    break;
                }
            }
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
        if (!t_script_equipment || unit == -1 || Race::Rolling(module)) return result;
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
            bool moved = FindSpotNear(module, unit, party.anchor, &spot) ||
                         FindSpot(module, unit, party.anchor, &spot, true);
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
