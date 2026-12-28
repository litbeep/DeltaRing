#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Shared Halo CE world-state helpers used by world repair and co-op resume.
namespace Halo1::Entry::World {
    inline constexpr size_t kSavePrefixSize = 20;
    inline constexpr char kSavePrefix[kSavePrefixSize] = "non compressed save";
    inline constexpr size_t kMaxStateSize = 0x1000000;
    inline constexpr int kPlayerStride = 0xC20;
    inline constexpr int kMaxPlayersArray = 16;
    inline constexpr size_t kLocalsSize = 232;
    inline constexpr size_t kControlSize = 596;
    inline constexpr size_t kMaxTags = 0x10000;

    // Where the part of the state lies that belongs to this machine: its id, which players it has, how they look and aim.
    struct OwnPart {
        size_t header = 0;
        size_t globals = 0;
        size_t players = 0;
        int player_count = 0;
        size_t locals = 0;
        size_t control = 0;
        size_t clock = 0;
    };

    // The engine notes in the map's own data when a sound that a script started will be over. Scripts wait for that, but
    // it is not part of the state: without the host's values a repaired machine drifted apart again seconds later.
    struct SoundTimes {
        int32_t end;
        int32_t handle; // this machine's own, -1 when nothing was started
    };
    static_assert(sizeof(SoundTimes) == 8);

    struct Holder {
        uint8_t* object = nullptr;
        uint8_t* live = nullptr;
        uint8_t* saved = nullptr;
        size_t size = 0;
    };

    bool InState(const uint8_t* live, size_t state_size, const void* ptr, size_t len, size_t& out_off);
    void ClearRequests(uintptr_t base);
    bool FindHolder(uintptr_t base, Holder& out);
    bool HasSave(uintptr_t base, const Holder& holder);
    void Install(uintptr_t base, const Holder& holder, const uint8_t* state);
    inline const uint8_t* Saved(const Holder& holder) { return holder.saved + kSavePrefixSize; }

    bool FindOwnPart(uintptr_t base, const uint8_t* live, size_t state_size, OwnPart& own);
    void PatchOwnPart(uint8_t* image, const uint8_t* from, const OwnPart& own);
    void ReadUnits(const uint8_t* image, const OwnPart& own, int32_t out[4]);

    std::vector<SoundTimes*> FindSoundTimes(uintptr_t base);
    void SetSoundTimes(const std::vector<SoundTimes*>& sounds, const uint8_t* from);

    std::string MapName(const uint8_t* header);
    bool StateValid(uintptr_t base, const void* state);
    void Steer(uintptr_t base, const int32_t units[4]);

    // Game thread only: true while the checkpoint in the holder came from another machine.
    bool Borrowed();
    void SetBorrowed(bool borrowed);
}
