#include "mcc/online/Halo1PlayerProbe.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

using MCC::Online::Halo1Probe::Capture;

struct Memory {
    static constexpr uintptr_t module = 0x10000000;
    static constexpr uintptr_t players = 0x20000000;
    static constexpr uintptr_t objects = 0x30000000;
    static constexpr uintptr_t globals = 0x40000000;
    static constexpr uintptr_t pool = 0x50000000;
    std::map<uintptr_t, std::vector<unsigned char>> blocks;

    template<class T> void put(uintptr_t address, T value) {
        auto block = --blocks.upper_bound(address);
        auto offset = address - block->first;
        assert(offset + sizeof(T) <= block->second.size());
        std::memcpy(block->second.data() + offset, &value, sizeof(T));
    }
    bool read(uintptr_t address, void* dest, size_t size) {
        auto block = blocks.upper_bound(address);
        if (block == blocks.begin()) return false;
        --block;
        auto offset = address - block->first;
        if (offset > block->second.size() || size > block->second.size() - offset) return false;
        std::memcpy(dest, block->second.data() + offset, size);
        return true;
    }
    auto capture() {
        return Capture(module, [this](uintptr_t a, void* p, size_t n) { return read(a, p, n); });
    }
    bool position(unsigned index, float (&out)[3]) {
        return MCC::Online::Halo1Probe::PlayerPosition(
            module, [this](uintptr_t a, void* p, size_t n) { return read(a, p, n); }, index, out);
    }
    Memory() {
        blocks[module + 0x1C40480].resize(8);
        blocks[module + 0x1C42248].resize(8);
        blocks[module + 0x2EA2D90].resize(8);
        blocks[players].resize(64 + 16 * 3104);
        blocks[objects].resize(64 + 16 * 12);
        blocks[globals].resize(256);
        put(module + 0x1C40480, players);
        put(module + 0x1C42248, objects);
        put(module + 0x2EA2D90, globals);
        put<int16_t>(players + 32, 16);
        put<uint16_t>(players + 34, 3104);
        put<int32_t>(players + 52, 64);
        put<int16_t>(objects + 32, 16);
        put<uint16_t>(objects + 34, 12);
        put<int32_t>(objects + 52, 64);
        for (unsigned i = 0; i < 4; ++i) {
            put<int32_t>(globals + 184 + 4 * i, -1);
            put<int32_t>(globals + 200 + 4 * i, -1);
        }
    }
    void player(unsigned index, int32_t unit) {
        put<uint16_t>(players + 64 + 3104 * index, 9);
        put<int32_t>(players + 64 + 3104 * index + 100, unit);
    }
    int32_t object(unsigned index, uint8_t type = 0) {
        put<uint16_t>(objects + 64 + 12 * index, 7);
        put<uint8_t>(objects + 64 + 12 * index + 3, type);
        put<int32_t>(objects + 64 + 12 * index + 8, 1000 + index * 1024);
        return (7 << 16) | index;
    }
};

int main() {
    Memory memory;
    auto empty = memory.capture();
    assert(empty.players == 0 && empty.player_bipeds == 0 && empty.locals == 0);

    auto host = memory.object(0), remote = memory.object(1), guest = memory.object(2);
    memory.player(0, host);
    memory.player(1, remote);
    memory.player(2, -1); // Guest enumerated as a player, but not spawned yet.
    auto counted = memory.capture();
    assert(counted.players == 3 && counted.player_bipeds == 2);
    memory.player(2, guest);
    memory.put<int16_t>(Memory::globals + 180, 2);
    memory.put<int32_t>(Memory::globals + 184, 9 << 16);
    memory.put<int32_t>(Memory::globals + 188, (9 << 16) | 2);
    memory.put<int32_t>(Memory::globals + 200, host);
    memory.put<int32_t>(Memory::globals + 204, guest);
    auto spawned = memory.capture();
    assert(spawned.players == 3 && spawned.player_bipeds == 3);
    assert(spawned.locals == 2 && spawned.local_biped_mask == 3);
    assert(spawned.local_players[1] == ((9 << 16) | 2) && spawned.local_units[1] == guest);

    float at[3] = {};
    assert(!memory.position(2, at)); // Object pool pointer not readable.
    memory.blocks[Memory::module + 0x2D9CDF8].resize(8);
    memory.blocks[Memory::pool].resize(8192);
    memory.put(Memory::module + 0x2D9CDF8, Memory::pool);
    memory.put<float>(Memory::pool + 1000 + 2 * 1024 + 52 + 0x18 + 4, 2.5f);
    assert(memory.position(2, at) && at[0] == 0.0f && at[1] == 2.5f);
    assert(!memory.position(3, at)); // No such player.

    memory.player(3, 2); // Saltless alias of the guest's existing object is not a fourth biped.
    assert(memory.capture().player_bipeds == 3);
    memory.player(3, (8 << 16) | 2); // Stale object generation.
    assert(memory.capture().player_bipeds == 3);
    memory.player(3, memory.object(3, 1)); // Vehicle, not biped.
    assert(memory.capture().player_bipeds == 3);
    memory.player(3, memory.object(3));
    assert(memory.capture().player_bipeds == 4);
    memory.put<int32_t>(Memory::objects + 64 + 12 * 3 + 8, -1); // Deleted object.
    assert(memory.capture().player_bipeds == 3);
    memory.player(3, 0x7FFF); // Out-of-range object reference.
    assert(memory.capture().player_bipeds == 3);

    memory.put<uint16_t>(Memory::players + 34, 512); // Wrong build/layout.
    assert(memory.capture().players == -1);
    memory.put<uint16_t>(Memory::players + 34, 3104);
    memory.put<int16_t>(Memory::players + 32, 17);
    assert(memory.capture().players == -1);
    memory.put<int16_t>(Memory::players + 32, 16);
    memory.put<int32_t>(Memory::players + 52, -1);
    assert(memory.capture().players == -1);
    memory.put<int32_t>(Memory::players + 52, 64);
    memory.blocks[Memory::players].resize(64 + 100); // Partial/unmapped player read.
    assert(memory.capture().player_bipeds == -1);
    memory.blocks.clear(); // Unloaded engine.
    assert(memory.capture().players == -1);
    std::puts("Halo 1 player probe: all regression checks passed.");
}
