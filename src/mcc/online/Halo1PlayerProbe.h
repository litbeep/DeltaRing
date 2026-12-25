#pragma once

#include <cstddef>
#include <cstdint>

// Read-only layout for Steam halo1.dll 1.3528.0.0. The reader must report failed
// reads; unavailable data must never masquerade as a valid zero-player snapshot.
namespace MCC::Online::Halo1Probe {
    struct Snapshot {
        int players = -1;
        int player_bipeds = -1;
        int locals = -1;
        int32_t local_players[4] = {-1, -1, -1, -1};
        int32_t local_units[4] = {-1, -1, -1, -1};
        unsigned local_biped_mask = 0;
    };

    struct Array {
        uintptr_t base = 0;
        int16_t capacity = 0;
        uint16_t stride = 0;
        int32_t offset = 0;

        uintptr_t entry(unsigned index) const {
            return base + offset + stride * index;
        }
    };

    template<class Reader, class T>
    bool Read(Reader& reader, uintptr_t address, T& value) {
        return reader(address, &value, sizeof(value));
    }

    template<class Reader>
    bool ReadArray(Reader& reader, uintptr_t pointer, int max_capacity,
                   uint16_t stride, Array& array) {
        return Read(reader, pointer, array.base) && array.base &&
            Read(reader, array.base + 32, array.capacity) &&
            Read(reader, array.base + 34, array.stride) &&
            Read(reader, array.base + 52, array.offset) &&
            array.capacity > 0 && array.capacity <= max_capacity &&
            array.stride == stride && array.offset >= 56 && array.offset < 0x4000000;
    }

    // Mirrors datum validation in sub_180BBB8D0 and object validation in
    // sub_180B389A4. Object type 0 is a biped; type 1 (vehicle) is not counted.
    template<class Reader>
    bool IsBiped(Reader& reader, const Array& objects, int32_t handle, bool& readable) {
        unsigned index = static_cast<uint32_t>(handle) & 0xFFFF;
        if (handle == -1 || index >= static_cast<unsigned>(objects.capacity))
            return false;
        uint16_t salt;
        uint8_t type;
        int32_t offset;
        auto entry = objects.entry(index);
        if (!Read(reader, entry, salt) || !Read(reader, entry + 3, type) ||
            !Read(reader, entry + 8, offset)) {
            readable = false;
            return false;
        }
        auto expected_salt = static_cast<uint32_t>(handle) >> 16;
        return salt && (!expected_salt || salt == expected_salt) && type == 0 && offset != -1;
    }

    template<class Reader>
    Snapshot Capture(uintptr_t module, Reader reader) {
        Snapshot result;
        Array players, objects;
        // players_set_local_player_index (RVA AE4758) identifies player_datum
        // stride 3104 and its unit handle at +100; +184/+200 map local players/units.
        if (!ReadArray(reader, module + 0x1C40480, 16, 3104, players) ||
            !ReadArray(reader, module + 0x1C42248, 32767, 12, objects))
            return result;

        int player_count = 0, biped_count = 0;
        int32_t units[16];
        bool readable = true;
        for (unsigned i = 0; i < static_cast<unsigned>(players.capacity); ++i) {
            uint16_t salt;
            int32_t unit;
            if (!Read(reader, players.entry(i), salt))
                return result;
            if (!salt) continue;
            if (!Read(reader, players.entry(i) + 100, unit))
                return result;
            ++player_count;
            if (!IsBiped(reader, objects, unit, readable)) continue;
            bool duplicate = false;
            for (int j = 0; j < biped_count; ++j)
                duplicate |= units[j] == (unit & 0xFFFF);
            if (!duplicate) units[biped_count++] = unit & 0xFFFF;
        }
        if (!readable) return result;
        result.players = player_count;
        result.player_bipeds = biped_count;

        uintptr_t globals = 0;
        int16_t locals = -1;
        if (Read(reader, module + 0x2EA2D90, globals) && globals &&
            Read(reader, globals + 180, locals) && locals >= 0 && locals <= 4 &&
            Read(reader, globals + 184, result.local_players) &&
            Read(reader, globals + 200, result.local_units)) {
            result.locals = locals;
            for (unsigned i = 0; i < 4; ++i) {
                if (IsBiped(reader, objects, result.local_units[i], readable))
                    result.local_biped_mask |= 1u << i;
            }
            if (!readable) {
                result.locals = -1;
                result.local_biped_mask = 0;
            }
        }
        return result;
    }

    // World position of a player's biped (object data +0x18). False when the player has no biped.
    template<class Reader>
    bool PlayerPosition(uintptr_t module, Reader reader, unsigned index, float (&out)[3]) {
        Array players, objects;
        uintptr_t pool = 0;
        uint16_t salt = 0;
        int32_t unit = -1, offset = -1;
        bool readable = true;
        return ReadArray(reader, module + 0x1C40480, 16, 3104, players) &&
            ReadArray(reader, module + 0x1C42248, 32767, 12, objects) &&
            index < static_cast<unsigned>(players.capacity) &&
            Read(reader, players.entry(index), salt) && salt &&
            Read(reader, players.entry(index) + 100, unit) &&
            IsBiped(reader, objects, unit, readable) && readable &&
            Read(reader, objects.entry(static_cast<uint32_t>(unit) & 0xFFFF) + 8, offset) &&
            Read(reader, module + 0x2D9CDF8, pool) && pool &&
            Read(reader, pool + offset + 52 + 0x18, out);
    }
}
