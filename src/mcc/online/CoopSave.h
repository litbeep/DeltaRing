#pragma once

#include "Roster.h"
#include "WorldLink.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace MCC::Online::CoopSave {
    constexpr char kMagic[8] = {'D', 'R', 'C', 'O', 'O', 'P', '1', 0};
    constexpr uint32_t kVersion = 1;
    constexpr size_t kMaxPacked = WorldLink::kMaxBytes;
    constexpr size_t kMaxRaw = 0x1000000 + 0x80000;

    // File header, no hidden padding.
    struct Head {
        char magic[8];
        uint32_t version;
        uint32_t head_size;
        uint8_t campaign[16];
        uint8_t map[16];
        uint64_t skulls;
        uint32_t options56;
        uint32_t options64;
        uint8_t difficulty;
        uint8_t machines;
        uint8_t players;
        uint8_t pad;
        int32_t tick;
        uint32_t seed;
        int32_t searches;
        uint32_t state_size;
        uint32_t raw_size;
        uint32_t packed_size;
        uint32_t pad2;
        uint64_t saved_at;
        uint64_t raw_hash;
        uint64_t head_hash; // covers everything before it
    };

    static_assert(sizeof(Head) == 120, "Head must be 120 bytes");
    static_assert(offsetof(Head, head_hash) == 112, "head_hash must be at offset 112");

    // FNV-1a 64 over everything before head_hash.
    inline uint64_t HashHead(const Head& h) {
        constexpr uint64_t kOffset = 14695981039346656037ULL;
        constexpr uint64_t kPrime = 1099511628211ULL;
        const auto* p = reinterpret_cast<const uint8_t*>(&h);
        uint64_t hash = kOffset;
        for (size_t i = 0; i < offsetof(Head, head_hash); ++i) {
            hash ^= p[i];
            hash *= kPrime;
        }
        return hash;
    }

    inline bool ValidHead(const Head& h, uint64_t file_size) {
        if (std::memcmp(h.magic, kMagic, sizeof(kMagic)) != 0)
            return false;
        if (h.version != kVersion || h.head_size != sizeof(Head))
            return false;
        if (h.packed_size == 0 || h.packed_size > kMaxPacked)
            return false;
        if (h.state_size == 0 || h.state_size > h.raw_size || h.raw_size > kMaxRaw)
            return false;
        if (file_size != static_cast<uint64_t>(sizeof(Head)) + static_cast<uint64_t>(h.packed_size))
            return false;
        if (h.players < 2 || h.players > Roster::kMaxPlayers)
            return false;
        if (h.machines < 2 || h.machines > Roster::kMaxMachines)
            return false;
        if (h.players < h.machines)
            return false;
        return h.head_hash == HashHead(h);
    }

    // Heads with players >= min_players; of these the newest with matching machines, else the newest.
    inline int Pick(const Head* heads, int count, int machines, int min_players) {
        if (!heads || count <= 0)
            return -1;
        int best_same = -1;
        int best_any = -1;
        for (int i = 0; i < count; ++i) {
            if (static_cast<int>(heads[i].players) < min_players)
                continue;
            if (best_any < 0 || heads[i].saved_at > heads[best_any].saved_at)
                best_any = i;
            if (static_cast<int>(heads[i].machines) == machines) {
                if (best_same < 0 || heads[i].saved_at > heads[best_same].saved_at)
                    best_same = i;
            }
        }
        return best_same >= 0 ? best_same : best_any;
    }

    inline std::string FileName(const uint8_t campaign[16], int players) {
        static constexpr char kHex[] = "0123456789abcdef";
        std::string name = "alpha_ring_coop_halo1_";
        name.reserve(22 + 32 + 7);
        for (int i = 0; i < 16; ++i) {
            const uint8_t b = campaign[i];
            name.push_back(kHex[b >> 4]);
            name.push_back(kHex[b & 0x0F]);
        }
        name.push_back('_');
        name += std::to_string(players);
        name += "p.sav";
        return name;
    }

    struct Save {
        Head head{};
        std::vector<uint8_t> packed;
    };

    bool Exists(const uint8_t campaign[16], int machines, int min_players);
    std::shared_ptr<const Save> Find(const uint8_t campaign[16], int machines, int min_players);
    std::shared_ptr<const Save> Load(const uint8_t campaign[16], int players);
    bool Unpack(const Save& save, std::vector<uint8_t>& raw);
    void Write(Head head, std::vector<uint8_t> raw);
}
