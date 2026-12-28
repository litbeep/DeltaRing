#include "Online.h"

#include "common.h"
#include "hook/Hook.h"
#include "mcc/mcc.h"
#include "mcc/module/patch/CPatch.h"
#include "offset_mcc.h"
#include "render/imgui/ImGui.h"

#include <imgui.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

namespace MCC::Online {
    namespace {
        constexpr uint32_t kMaxPlayers = 16;
        constexpr uint32_t kHalo2MaxPlayers = 4;

        // Campaign database player limits (engine and roster, Halo 1 and Halo 2).
        constexpr size_t kHalo1Engine = 0x14C;
        constexpr size_t kHalo1Roster = 0x150;
        constexpr size_t kHalo2Engine = 0x4DC;
        constexpr size_t kHalo2Roster = 0x4E0;

        std::atomic<bool> s_available{false}; // set last: the render thread's Tick may already be running
        void** s_campaigns = nullptr;
        uint8_t* s_group_limit = nullptr;
        uint8_t* s_quick_limit = nullptr;
        std::atomic<int> s_halo1_override{0};
        std::mutex s_notice_mutex;
        std::string s_notice_text;
        uint64_t s_notice_until = 0;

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
        s_quick_limit = nullptr;

        if (AlphaRing::Hook::IsWS())
            return true;
        if (!AlphaRing::Found({OFFSET_MCC_PV_CAMPAIGNS, OFFSET_MCC_REMOTE_PLAYER_LIMIT}))
            return true;

        auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
        if (!base)
            return true;

        s_campaigns = reinterpret_cast<void**>(base + OFFSET_MCC_PV_CAMPAIGNS);
        s_group_limit = base + OFFSET_MCC_REMOTE_PLAYER_LIMIT;
        if (AlphaRing::Found({OFFSET_MCC_QUICK_PLAYER_LIMIT}))
            s_quick_limit = base + OFFSET_MCC_QUICK_PLAYER_LIMIT;
        s_available = true;
        return true;
    }

    void Tick() {
        if (!s_available || !s_campaigns || !s_group_limit)
            return;

        uint8_t want = static_cast<uint8_t>(kMaxPlayers);
        if (s_quick_limit && *s_quick_limit != want) {
            CPatch::apply(s_quick_limit, &want, 1);
            LOG_INFO("[Online] quick limit -> {}", want);
        }

        void* database = *s_campaigns;
        if (!database)
            return;

        // Raise the Halo 1 campaign database limits and classic group limit to 16; Halo 2 stays at 4.
        if (read_u32(database, kHalo1Engine) != kMaxPlayers ||
            read_u32(database, kHalo1Roster) != kMaxPlayers ||
            read_u32(database, kHalo2Engine) != kHalo2MaxPlayers ||
            read_u32(database, kHalo2Roster) != kHalo2MaxPlayers) {
            write_u32(database, kHalo1Engine, kMaxPlayers);
            write_u32(database, kHalo1Roster, kMaxPlayers);
            write_u32(database, kHalo2Engine, kHalo2MaxPlayers);
            write_u32(database, kHalo2Roster, kHalo2MaxPlayers);
            LOG_INFO("[Online] campaign limits -> h1={} h2={}", kMaxPlayers, kHalo2MaxPlayers);
        }

        if (*s_group_limit != want) {
            CPatch::apply(s_group_limit, &want, 1);
            LOG_INFO("[Online] group limit -> {}", want);
        }
    }

    int Halo1Override() {
        return s_halo1_override.load(std::memory_order_relaxed);
    }

    bool SetHalo1Override(int n) {
        if (n != 0 && (n < 2 || n > static_cast<int>(kMaxPlayers)))
            return false;
        if (!s_available || MCC::IsInGame())
            return false;

        s_halo1_override.store(n, std::memory_order_relaxed);
        LOG_INFO("[Online] Halo 1 override -> {}", n);
        return true;
    }

    void Notice(const char* text, int ms) {
        std::lock_guard<std::mutex> lock(s_notice_mutex);
        if (!text || !text[0] || ms <= 0) {
            s_notice_text.clear();
            s_notice_until = 0;
            return;
        }
        s_notice_text = text;
        s_notice_until = GetTickCount64() + static_cast<uint64_t>(ms);
    }

    bool NoticeShown() {
        std::lock_guard<std::mutex> lock(s_notice_mutex);
        return !s_notice_text.empty() && GetTickCount64() < s_notice_until;
    }

    void DrawNotice() {
        std::string text;
        {
            std::lock_guard<std::mutex> lock(s_notice_mutex);
            if (s_notice_text.empty() || GetTickCount64() >= s_notice_until)
                return;
            text = s_notice_text;
        }
        ImFont* font = AlphaRing::Render::ImGui::MenuFont();
        if (!font)
            font = ::ImGui::GetFont();
        if (!font)
            return;

        ImVec2 display = ::ImGui::GetIO().DisplaySize;
        if (display.x <= 0.0f || display.y <= 0.0f)
            return;

        // Keep text readable at both 1080p and 4K.
        float scale = display.y / 1080.0f;
        if (scale < 0.75f)
            scale = 0.75f;
        float font_size = font->FontSize * scale;
        if (font_size < 18.0f)
            font_size = 18.0f;

        ImVec2 text_size = font->CalcTextSizeA(font_size, display.x * 0.85f, 0.0f, text.c_str());
        float pad_x = 18.0f * scale;
        float pad_y = 10.0f * scale;
        float x = (display.x - text_size.x) * 0.5f;
        float y = display.y * 0.06f;

        ImDrawList* dl = ::ImGui::GetForegroundDrawList();
        if (!dl)
            return;
        ImVec2 p0{x - pad_x, y - pad_y};
        ImVec2 p1{x + text_size.x + pad_x, y + text_size.y + pad_y};
        dl->AddRectFilled(p0, p1, IM_COL32(12, 16, 22, 215), 8.0f * scale);
        dl->AddRect(p0, p1, IM_COL32(255, 255, 255, 60), 8.0f * scale, 0, 1.5f * scale);
        dl->AddText(font, font_size, ImVec2{x, y}, IM_COL32(245, 248, 252, 255), text.c_str());
    }
}
