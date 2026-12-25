#include "Online.h"

#include "common.h"
#include "hook/Hook.h"
#include "mcc/mcc.h"
#include "mcc/module/patch/CPatch.h"
#include "offset_mcc.h"

#include "imgui.h"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace MCC::Online {
    namespace {
        constexpr uint32_t kMaxPlayers = 4;

        // Campaign database player limits (engine and roster, Halo 1 and Halo 2).
        constexpr size_t kHalo1Engine = 0x14C;
        constexpr size_t kHalo1Roster = 0x150;
        constexpr size_t kHalo2Engine = 0x4DC;
        constexpr size_t kHalo2Roster = 0x4E0;

        std::atomic<bool> s_available{false}; // set last: the render thread's Tick may already be running
        void** s_campaigns = nullptr;
        uint8_t* s_group_limit = nullptr;
        std::atomic<int> s_halo1_players{0};

        uint32_t read_u32(void* base, size_t offset) {
            return *reinterpret_cast<uint32_t*>(reinterpret_cast<char*>(base) + offset);
        }

        void write_u32(void* base, size_t offset, uint32_t value) {
            CPatch::apply(reinterpret_cast<char*>(base) + offset, &value, sizeof(value));
        }
    }

    bool Initialize() {
        s_available = false;
        s_campaigns = nullptr;
        s_group_limit = nullptr;

        if (AlphaRing::Hook::IsWS())
            return true;
        if (!AlphaRing::Found({OFFSET_MCC_PV_CAMPAIGNS, OFFSET_MCC_REMOTE_PLAYER_LIMIT}))
            return true;

        auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
        if (!base)
            return true;

        s_campaigns = reinterpret_cast<void**>(base + OFFSET_MCC_PV_CAMPAIGNS);
        s_group_limit = base + OFFSET_MCC_REMOTE_PLAYER_LIMIT;
        s_available = true;
        return true;
    }

    void Tick() {
        if (!s_available || !s_campaigns || !s_group_limit)
            return;

        void* database = *s_campaigns;
        if (!database)
            return;

        // Raise the campaign database limits and classic group limit to 4 when they differ.
        if (read_u32(database, kHalo1Engine) != kMaxPlayers ||
            read_u32(database, kHalo1Roster) != kMaxPlayers ||
            read_u32(database, kHalo2Engine) != kMaxPlayers ||
            read_u32(database, kHalo2Roster) != kMaxPlayers) {
            write_u32(database, kHalo1Engine, kMaxPlayers);
            write_u32(database, kHalo1Roster, kMaxPlayers);
            write_u32(database, kHalo2Engine, kMaxPlayers);
            write_u32(database, kHalo2Roster, kMaxPlayers);
            LOG_INFO("[Online] campaign limits -> {}", kMaxPlayers);
        }

        uint8_t want = static_cast<uint8_t>(kMaxPlayers);
        if (*s_group_limit != want) {
            CPatch::apply(s_group_limit, &want, 1);
            LOG_INFO("[Online] group limit -> {}", want);
        }
    }

    int Halo1Players() {
        return s_halo1_players.load(std::memory_order_relaxed);
    }

    bool SetHalo1Players(int n) {
        if (n != 0 && n != 3 && n != 4)
            return false;
        if (!s_available || MCC::IsInGame())
            return false;

        s_halo1_players.store(n, std::memory_order_relaxed);
        LOG_INFO("[Online] Halo 1 players -> {}", n);
        return true;
    }

    void ImGuiContext() {
        static bool show_window = false;
        if (ImGui::BeginMainMenuBar()) {
            ImGui::MenuItem("Online Co-op", nullptr, &show_window);
            ImGui::EndMainMenuBar();
        }

        if (!show_window)
            return;

        if (ImGui::Begin("Online Co-op", &show_window)) {
            static const char* const kItems[] = {"Off", "3", "4 (experimental)"};
            static const int kValues[] = {0, 3, 4};

            int current = Halo1Players();
            int index = (current == 3) ? 1 : (current == 4 ? 2 : 0);

            ImGui::BeginDisabled(!s_available || MCC::IsInGame());
            if (ImGui::Combo("Halo 1 players", &index, kItems, IM_ARRAYSIZE(kItems)))
                SetHalo1Players(kValues[index]);
            ImGui::EndDisabled();

            ImGui::TextWrapped("Every machine needs the same choice and the same build.");
        }
        ImGui::End();
    }
}
