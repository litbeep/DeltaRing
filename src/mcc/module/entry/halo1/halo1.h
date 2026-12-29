#pragma once

#include <halo1.h>

#include "mcc/module/entry/entry.h"
#include "mcc/online/Roster.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace MCC::Online::CoopSave { struct Save; }

extern EntrySet g_pHalo1EntrySet;
inline EntrySet* Halo1EntrySet() {return &g_pHalo1EntrySet;};

#define Halo1Entry(name, offset, returnType, pDetour, ...) \
    returnType pDetour(__VA_ARGS__); \
    typedef returnType (*pDetour##_t)(...); \
    ::Entry name(Halo1EntrySet(), offset, pDetour, entry_feature); \
    returnType pDetour(__VA_ARGS__)

namespace Halo1::Entry {
    namespace Splitscreen {
        const ::AlphaRing::Feature& Hooks(); // its hooks and offsets, which Anniversary graphics with 3-4 players require
        bool ClassicShown(__int64 module);   // Classic graphics are on screen (Back switches them in a mission)
    }

    namespace Anniversary {
        bool Quad(__int64 module); // 3-4 players drawn in quarters, Anniversary graphics (anniversary.cpp)
    }

    namespace HotJoin {
        bool Available();
        void Start(bool on); // as a mission starts (graphics.cpp): whether it's a hot-join one (hotjoin.cpp)
        int Participants(__int64 module);
    }

    namespace NextMission {
        void Start(__int64 module, bool online); // as a mission starts (graphics.cpp), before the game runs its first frame
    }

    namespace Resume { // goes on from a co-op checkpoint of an earlier session (resume.cpp)
        // players: 0 while the machines haven't agreed. gone: the host's list of machines that dropped out, a bit per place in `ids`.
        struct Machines { uint64_t ids[MCC::Online::Roster::kMaxMachines]; int count; int self; int host; int players; uint32_t gone; };
        struct Packet { uint64_t from; const uint8_t* data; int size; };
        bool Available();                                                  // the engine side can do it in this build
        void Arm(std::shared_ptr<const MCC::Online::CoopSave::Save> save);   // the next mission, if it is the save's
        void Start(uintptr_t base, const uint8_t* options, bool online);  // graphics.cpp, before the original game_start
        void Reset();                                                     // halo1.dll goes away (from Online's Reset)
        bool IsPacket(const void* data, size_t size);
        void Service(uint64_t now, const Machines& machines, const std::vector<Packet>& packets,
                     const std::function<void(uint64_t to, const void* data, int size)>& push);
        void BeforePending(uintptr_t base, int client);
        void AfterPending(uintptr_t base, int client);
        void StateTick(int kind, bool done);
        void Mark(uint8_t record[108]);
        bool BeforeLoad(uintptr_t base);
        void AfterLoad(uintptr_t base);
        void Repaired();                                                  // this machine got the host's world instead (repair.cpp)
        int  Stage();                                                     // 0 nothing, 1 waiting/asking, 2 save in place, 3 loading, 4 loaded, 5 given up
    }

    namespace Regroup { // missions with 3-4 players (regroup.cpp), from hot join's spawn hooks
        constexpr int kPlayers = 16;

        // (players) lists those with a unit, last record first: the one the scripts call 1, and those after it.
        struct Party {
            int anchor = -1, anchor_index = -1; // unit and record
            int count = 0;                      // extras
            int unit[kPlayers - 2], index[kPlayers - 2];
        };

        struct Karts {
            int count = 0;
            int handle[(kPlayers - 1) / 2];
        };

        struct Point {
            float x, y, z;
        };

        int Records(__int64 module);
        bool Exists(__int64 module, int index);
        int Unit(__int64 module, int index);
        int Vehicle(__int64 module, int unit);
        Point Origin(__int64 module, int object);
        Party Extras(__int64 module);
        int Kart(__int64 module);
        Karts SpareKarts(__int64 module, int kart);
        const char* VolumeName(__int64 module, short volume);
        char* SeatLabel(__int64 module, int vehicle, const char* name, int index = -1);
        int NamedObject(__int64 module, const char* name);
        char* TagBlock(__int64 module, int address);

        // A spot (point, facing) beside a teammate for a player who finds the starting places taken (start -1) or deserted.
        bool StartSpot(__int64 module, int player, int participants, short start, float spot[4]);
        bool Bring(__int64 module, int unit, const int* beside, int count, short volume);
        void Settle(__int64 module, int player); // once that player has a body
        void Update(__int64 module);             // each tick
        void Walk(__int64 module);               // each tick, once the players' input is in
    }

    namespace Race { // added karts count in Cursed Halo's races (race.cpp)
        void Update(__int64 module);
        void Forget(__int64 module, int kart);
        bool Test(__int64 module, short volume, int object, bool* result);
        bool Rolling(__int64 module);
    }

    namespace ReversePistol { // weapons\reverse\reverse look flip without profile save (reversepistol.cpp)
        void Update(__int64 module); // each tick, from hotjoin.cpp
        void Reset();                // halo1.dll goes away, from hotjoin.cpp
    }

    namespace Dropout { // players whose machine is gone (dropout.cpp), from hot join's hooks
        void Before(__int64 module);
        void After(__int64 module);
        bool Holds(int player);
    }

    namespace Crowd { // script lists, respawns, checkpoints and wait-for-everyone gates with 3-16 players (crowd.cpp)
        namespace Lists {
            void Update(); // each tick, before the original players_update
        }
        namespace Respawn {
            void Beside(__int64 module, int* other, void** where); // from hotjoin.cpp's move_beside
        }
        namespace Gate {
            char Test(__int64 module, short volume, int list, char everybody); // from hazards.cpp's objects_in_trigger
        }
    }

    namespace Repair { // replaces a drifted client's world with the host's (repair.cpp)
        using PushFn = std::function<void(uint64_t to, const void* data, int size)>;
        struct State {
            bool holding = false;
            int repairs = 0;
            int failed = 0;
        };
        void Reset();
        void Drifted();
        bool ClientFrame(uintptr_t base, int client, uint32_t nonce, bool ready);
        int SkipUntil();
        void HostFrame(uintptr_t base, uint32_t nonce, int end);
        bool IsPacket(const void* data, size_t size);
        void HostPacket(uint64_t from, int client, uint32_t nonce, const void* data, size_t size, uint64_t now);
        void ClientPacket(const void* data, size_t size, uint64_t now);
        void ServiceHost(uint64_t now, const PushFn& push);
        void ServiceClient(uint64_t now, uint64_t host_id, const PushFn& push);
        uint32_t Clients(uint64_t now); // on the host: who is being repaired, a bit per client
        State GetState();
    }

    namespace Online {
        struct Status {
            int client = -1;
            int end = 0;
            int next = 0;
            int waiting = 0;
            int desync_tick = -1;
            int players = 0;
            int ready = 0;
            int machines = 0;
            int locals = 0;
            int repairs = 0;
            int resume = 0;
            bool active = false;
            bool started = false;
            bool holding = false;
        };
        Status GetStatus();
        uint32_t Gone();
        bool IsClient();
        int Client();
        void Append(const void* record);
        void Resume(int tick, uint32_t gone);
    }
}
