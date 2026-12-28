// Halo CE loads the multiplayer map Battle Creek as a stand-in for every Workshop map. A PC without Halo CE multiplayer lacks that
// file and stays on the loading screen for good. MCC asks a squad only for the Workshop item, so ask for multiplayer as well.
#include "WorkshopContent.h"

#include "common.h"
#include "hook/Hook.h"
#include "MinHook.h"
#include "offset_mcc.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace MCC::Online::WorkshopContent {
    namespace {
        constexpr int kHaloCE = 0;
        constexpr int kMultiplayer = 1;

        const AlphaRing::Feature s_offsets{"Workshop content check", {
            OFFSET_MCC_PV_PARTY, OFFSET_MCC_PV_CAMPAIGNS, OFFSET_MCC_PV_LIBRARY, OFFSET_MCC_PF_CAMPAIGN_START,
            OFFSET_MCC_PF_SQUAD_HAS_CONTENT, OFFSET_MCC_PF_HAS_CONTENT, OFFSET_MCC_PF_FIND_MAP}};

        uintptr_t s_base = 0; // 0: off

        // Laid out like MCC's std::vector<int>, which the check only reads.
        struct ContentIds {
            const int* first;
            const int* last;
            const int* end;
        };

        template<class T>
        T Read(const void* at, size_t offset) {
            T value;
            std::memcpy(&value, static_cast<const char*>(at) + offset, sizeof(value));
            return value;
        }

        template<class R, class... Args>
        R Virtual(void* object, size_t index, Args... args) {
            auto table = *static_cast<void***>(object);
            return reinterpret_cast<R(__fastcall*)(void*, Args...)>(table[index])(object, args...);
        }

        // The game's own maps have a short number, 0x8888 and nothing after it.
        bool IsWorkshop(const void* map) {
            constexpr uint8_t empty[16]{};
            if (std::memcmp(map, empty, sizeof(empty)) == 0)
                return false;
            return Read<uint16_t>(map, 6) != 0x8888 || Read<uint64_t>(map, 8) != 0;
        }

        bool IsHaloCE(const void* map) {
            auto* library = *reinterpret_cast<void**>(s_base + OFFSET_MCC_PV_LIBRARY);
            auto* all = library ? Read<void*>(library, 32) : nullptr;
            auto* maps = all ? Read<void*>(all, 136) : nullptr;
            if (!maps)
                return false;
            auto* found = reinterpret_cast<void*(__fastcall*)(void*, const void*)>(s_base + OFFSET_MCC_PF_FIND_MAP)(maps, map);
            return found && Virtual<int>(found, 1) == kHaloCE;
        }

        // MCC names content by one of its maps. Any Halo CE multiplayer map stands for the whole package.
        int MultiplayerId() {
            struct Entry { // 16 bytes
                uint8_t mode; // 0 campaign, 1 multiplayer
                uint8_t pad[3];
                int16_t id;
                int16_t pad2;
                int unknown;
                int game;
            };
            static_assert(sizeof(Entry) == 16);
            const auto* database = *reinterpret_cast<const char**>(s_base + OFFSET_MCC_PV_CAMPAIGNS);
            if (!database)
                return -1;
            const auto* entry = Read<const Entry*>(database, 16832);
            const auto* end = Read<const Entry*>(database, 16840);
            for (; entry && entry < end; ++entry)
                if (entry->mode == kMultiplayer && entry->game == kHaloCE && entry->id > 0)
                    return entry->id;
            return -1;
        }

        DefDetourFunction(int64_t, __fastcall, CampaignStart, char* screen) {
            if (auto* campaign = Read<void*>(screen, 9328)) {
                auto* mission = Virtual<void*>(campaign, 8, static_cast<unsigned int>(Read<uint16_t>(screen, 9340)));
                if (mission && !Ready(screen, Virtual<const void*>(mission, 2)))
                    return 0;
            }
            return ppOriginal_CampaignStart(screen);
        }
    }

    bool Ready(void* ui, const void* map) {
        if (!s_base || !map || !IsWorkshop(map) || !IsHaloCE(map))
            return true;

        if (!reinterpret_cast<bool(__fastcall*)(int, int)>(s_base + OFFSET_MCC_PF_HAS_CONTENT)(kHaloCE, kMultiplayer)) {
            LOG_INFO("[WC] not started: this PC lacks Halo CE multiplayer");
            return false;
        }

        auto* party = *reinterpret_cast<void**>(s_base + OFFSET_MCC_PV_PARTY);
        int id = MultiplayerId();
        if (!party || id < 0)
            return true;
        ContentIds ids{&id, &id + 1, &id + 1};
        if (!reinterpret_cast<bool(__fastcall*)(void*, void*, const ContentIds*)>(s_base + OFFSET_MCC_PF_SQUAD_HAS_CONTENT)(party, ui, &ids)) {
            LOG_INFO("[WC] not started: somebody in the squad lacks Halo CE multiplayer");
            return false;
        }
        LOG_INFO("[WC] everybody has Halo CE multiplayer (content {})", id);
        return true;
    }

    void Initialize() {
        if (AlphaRing::Hook::IsWS())
            return;
        if (auto missing = s_offsets.Missing()) {
            LOG_WARNING("[Offsets] no {}: {} isn't in this build", s_offsets.Name(), missing->name);
            return;
        }
        auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        if (!base)
            return;

        auto* target = reinterpret_cast<void*>(base + OFFSET_MCC_PF_CAMPAIGN_START);
        MH_STATUS status = MH_CreateHook(target, (void*)&CampaignStart, (void**)&ppOriginal_CampaignStart);
        if (status == MH_OK)
            status = MH_EnableHook(target);
        if (status != MH_OK) {
            LOG_WARNING("MCC: Workshop content check failed to hook ({})", int(status));
            return;
        }
        s_base = base;
        LOG_INFO("MCC: Workshop content check installed");
    }
}
