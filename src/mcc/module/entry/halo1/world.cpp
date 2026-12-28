#include "world.h"

#include "halo1.h"

#include <algorithm>
#include <cstring>

namespace Halo1::Entry::World {
    namespace {
        using StateValidFn = char (*)(const void*);
        using ControlUnitFn = void (*)(int, int);

        // Game thread only.
        bool s_borrowed = false;
    }

    bool InState(const uint8_t* live, size_t state_size, const void* ptr, size_t len, size_t& out_off) {
        if (!live || !ptr)
            return false;
        uintptr_t p = reinterpret_cast<uintptr_t>(ptr);
        uintptr_t s = reinterpret_cast<uintptr_t>(live);
        if (p < s)
            return false;
        size_t off = p - s;
        if (off > state_size || len > state_size - off)
            return false;
        out_off = off;
        return true;
    }

    void ClearRequests(uintptr_t base) {
        auto* req = reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_REQUESTS);
        req[0x00] = 0; // restart
        req[0x02] = 0; // load
        req[0x04] = 0; // saving when safe
        req[0x07] = 0; // save now
        req[0x17] = 0; // everybody dead
        req[0x18] = 0;
        int16_t none = -1;
        int16_t zero = 0;
        std::memcpy(req + 0x1E, &none, sizeof(none)); // level section
        std::memcpy(req + 0x3C, &zero, sizeof(zero));
        std::memcpy(req + 0x3E, &zero, sizeof(zero));
    }

    bool FindHolder(uintptr_t base, Holder& out) {
        out = {};
        auto* holder = *reinterpret_cast<uint8_t**>(base + OFFSET_HALO1_PV_SAVE_HOLDER);
        if (!holder)
            return false;
        auto* live = *reinterpret_cast<uint8_t**>(holder + 56);
        auto* saved = *reinterpret_cast<uint8_t**>(holder + 40);
        int32_t state_size = *reinterpret_cast<int32_t*>(holder + 64);
        if (!live || !saved || state_size <= 0 || static_cast<size_t>(state_size) > kMaxStateSize)
            return false;
        out.object = holder;
        out.live = live;
        out.saved = saved;
        out.size = static_cast<size_t>(state_size);
        return true;
    }

    bool HasSave(uintptr_t base, const Holder& holder) {
        return holder.object != nullptr && holder.saved != nullptr && holder.object[32] != 0 &&
               *reinterpret_cast<const int32_t*>(holder.object + 48) == static_cast<int32_t>(holder.size + kSavePrefixSize) &&
               *reinterpret_cast<const uint8_t*>(base + OFFSET_HALO1_PV_SAVE_THERE) != 0;
    }

    void Install(uintptr_t base, const Holder& holder, const uint8_t* state) {
        std::memcpy(holder.saved, kSavePrefix, kSavePrefixSize);
        std::memcpy(holder.saved + kSavePrefixSize, state, holder.size);
        *reinterpret_cast<int32_t*>(holder.object + 48) = static_cast<int32_t>(holder.size + kSavePrefixSize);
        holder.object[32] = 1;
        *reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_SAVE_THERE) = 1;
    }

    bool FindOwnPart(uintptr_t base, const uint8_t* live, size_t state_size, OwnPart& own) {
        auto pointer = [&](const AlphaRing::Offset& offset) {
            return *reinterpret_cast<const uint8_t* const*>(base + offset);
        };
        auto find = [&](const uint8_t* object, size_t at, size_t length, size_t& out) {
            return object && InState(live, state_size, object + at, length, out);
        };
        const uint8_t* players = pointer(OFFSET_HALO1_PV_PLAYERS);
        if (!players)
            return false;
        int16_t capacity = 0;
        int16_t stride = 0;
        int32_t data = 0;
        std::memcpy(&capacity, players + 32, sizeof(capacity));
        std::memcpy(&stride, players + 34, sizeof(stride));
        std::memcpy(&data, players + 52, sizeof(data));
        if (stride != kPlayerStride || capacity < 0 || data < 0)
            return false;
        own.player_count = (std::min)(static_cast<int>(capacity), kMaxPlayersArray);
        return find(players, static_cast<size_t>(data), static_cast<size_t>(own.player_count) * kPlayerStride, own.players) &&
               find(pointer(OFFSET_HALO1_PV_SAVE_HEADER), 312, 8, own.header) &&
               find(pointer(OFFSET_HALO1_PV_GAME_GLOBALS), 24, 8, own.globals) &&
               find(pointer(OFFSET_HALO1_PV_LOCAL_PLAYERS), 0, kLocalsSize, own.locals) &&
               find(pointer(OFFSET_HALO1_PV_PLAYER_CONTROL), 0, kControlSize, own.control) &&
               find(pointer(OFFSET_HALO1_PV_GAME_TIME), 12, 4, own.clock);
    }

    // `from`: a state of this machine.
    void PatchOwnPart(uint8_t* image, const uint8_t* from, const OwnPart& own) {
        const size_t players_data_off = own.players;
        const size_t local_globals_off = own.locals;
        const int players_cap = own.player_count;
        std::memcpy(image + own.header, from + own.header, 8);
        std::memcpy(image + own.globals, from + own.globals, 8);
        std::memcpy(image + own.control, from + own.control, kControlSize);

        for (int i = 0; i < players_cap; ++i) {
            size_t rec_off = players_data_off + static_cast<size_t>(i) * static_cast<size_t>(kPlayerStride);
            image[rec_off + 27] = from[rec_off + 27];
            std::memcpy(image + rec_off + 132, from + rec_off + 132, 76);
        }

        std::memcpy(image + local_globals_off, from + local_globals_off, kLocalsSize);
        const size_t pairs[2][2] = {{4, 20}, {184, 200}};
        for (const auto& pair : pairs) {
            for (int slot = 0; slot < 4; ++slot) {
                size_t h_off = local_globals_off + pair[0] + static_cast<size_t>(slot) * 4;
                size_t u_off = local_globals_off + pair[1] + static_cast<size_t>(slot) * 4;
                int32_t handle = -1;
                std::memcpy(&handle, image + h_off, sizeof(handle));
                if (handle == -1)
                    continue;

                int32_t index = handle & 0xFFFF;
                int32_t new_handle = -1;
                int32_t new_unit = -1;
                if (index >= 0 && index < players_cap) {
                    size_t rec_off = players_data_off + static_cast<size_t>(index) * static_cast<size_t>(kPlayerStride);
                    int16_t salt = 0;
                    std::memcpy(&salt, image + rec_off, sizeof(salt));
                    if (salt != 0) {
                        new_handle = (static_cast<int32_t>(static_cast<uint16_t>(salt)) << 16) | index;
                        std::memcpy(&new_unit, image + rec_off + 100, sizeof(new_unit));
                    }
                }
                std::memcpy(image + h_off, &new_handle, sizeof(new_handle));
                std::memcpy(image + u_off, &new_unit, sizeof(new_unit));
            }
        }
    }

    void ReadUnits(const uint8_t* image, const OwnPart& own, int32_t out[4]) {
        for (int slot = 0; slot < 4; ++slot)
            std::memcpy(&out[slot], image + own.locals + 200 + 4 * slot, sizeof(int32_t));
    }

    // Of all sounds of the map, in the order of its tags, which is the same on every machine.
    std::vector<SoundTimes*> FindSoundTimes(uintptr_t base) {
        constexpr uint32_t kSoundClass = 0x736E6421; // 'snd!'
        std::vector<SoundTimes*> out;
        auto* data = *reinterpret_cast<uint8_t**>(base + OFFSET_HALO1_PV_TAG_DATA);
        const auto file_base = *reinterpret_cast<const int64_t*>(base + OFFSET_HALO1_PV_TAG_DATA_ADDRESS);
        const auto* tags = *reinterpret_cast<const uint8_t* const*>(base + OFFSET_HALO1_PV_TAGS);
        if (!data || !tags)
            return out;
        int32_t count = 0;
        std::memcpy(&count, data + 12, sizeof(count));
        for (int32_t i = 0; i < count && i < static_cast<int32_t>(kMaxTags); ++i) {
            uint32_t type = 0;
            int32_t offset = 0;
            std::memcpy(&type, tags + 32 * static_cast<size_t>(i), sizeof(type));
            std::memcpy(&offset, tags + 32 * static_cast<size_t>(i) + 20, sizeof(offset));
            if (type == kSoundClass && offset != 0)
                out.push_back(reinterpret_cast<SoundTimes*>(data + (offset - file_base) + 144));
        }
        return out;
    }

    void SetSoundTimes(const std::vector<SoundTimes*>& sounds, const uint8_t* from) {
        for (size_t i = 0; i < sounds.size(); ++i) {
            SoundTimes host{};
            std::memcpy(&host, from + i * sizeof(host), sizeof(host));
            sounds[i]->end = host.end;
            // Stopping a sound only clears its end if there is a handle; the engine checks it before use.
            if (host.handle == -1 || sounds[i]->handle == -1)
                sounds[i]->handle = host.handle;
        }
    }

    std::string MapName(const uint8_t* header) {
        const char* name = reinterpret_cast<const char*>(header) + 4;
        return std::string(name, strnlen(name, 255));
    }

    bool StateValid(uintptr_t base, const void* state) {
        return reinterpret_cast<StateValidFn>(base + OFFSET_HALO1_PF_STATE_VALID)(state) != 0;
    }

    void Steer(uintptr_t base, const int32_t units[4]) {
        // The control block names the unit twice. With only one of them set, a player whose body in this world is another one
        // than before (they died, or have another seat) stands still, or the game crashes on the old handle.
        auto body = reinterpret_cast<ControlUnitFn>(base + OFFSET_HALO1_PF_CONTROL_BODY);
        auto steer = reinterpret_cast<ControlUnitFn>(base + OFFSET_HALO1_PF_CONTROL_UNIT);
        for (int slot = 0; slot < 4; ++slot) {
            body(slot, units[slot]);
            steer(slot, units[slot]);
        }
    }

    bool Borrowed() {
        return s_borrowed;
    }

    void SetBorrowed(bool borrowed) {
        s_borrowed = borrowed;
    }
}
