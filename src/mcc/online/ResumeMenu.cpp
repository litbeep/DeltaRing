// MCC never resumes a co-op checkpoint, even with two machines. Co-op checkpoints never update its Resume record.
#include "ResumeMenu.h"

#include "common.h"
#include "global/Global.h"
#include "hook/Hook.h"
#include "mcc/module/entry/halo1/halo1.h"
#include "mcc/online/CoopSave.h"
#include "mcc/online/Roster.h"
#include "mcc/online/WorkshopContent.h"
#include "mcc/splitscreen/Splitscreen.h"
#include "MinHook.h"
#include "offset_mcc.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

namespace MCC::Online::ResumeMenu {
    namespace {
        const AlphaRing::Feature s_offsets{"co-op resume menu", {
            OFFSET_MCC_PV_PARTY, OFFSET_MCC_PF_RESUME_THERE, OFFSET_MCC_PF_RESUME_PRESSED,
            OFFSET_MCC_PF_RESUME_CHECK, OFFSET_MCC_PF_RESUME_BUILD, OFFSET_MCC_PF_CAMPAIGN_LAUNCH}};

        char** s_party = nullptr;
        int64_t (__fastcall* s_resume_build)(void*, int, const uint8_t*) = nullptr;

        struct Choice {
            std::shared_ptr<const CoopSave::Save> save;
            uint32_t title = 0;
            const uint8_t* campaign = nullptr;
        };

        // The choice lives through the button handler. Only its synchronous build can use the save to launch.
        Choice s_chosen;
        std::shared_ptr<const CoopSave::Save> s_launch;

        int SquadSize() {
            const char* party = *s_party;
            return party ? *reinterpret_cast<const int*>(party + 3360) : 0;
        }

        int MinPlayers(int squad) {
            auto* setting = AlphaRing::Global::MCC::Splitscreen();
            if (!setting || !setting->b_override)
                return squad;
            return squad + std::clamp(MCC::Splitscreen::PlayerCount(), 1, Roster::kMaxPlayers) - 1;
        }

        bool Usable(uint32_t title, int squad) {
            return title == 0 && squad >= 2 && squad <= Roster::kMaxMachines && Halo1::Entry::Resume::Available();
        }

        const uint8_t* SaveCampaign(const uint8_t* campaign) {
            constexpr uint8_t empty[16]{};
            static constexpr uint8_t stock[16]{0, 0, 0, 0, 0x01, 0, 0x11, 0x11};
            return std::memcmp(campaign, empty, sizeof(empty)) == 0 ? stock : campaign;
        }

        DefDetourFunction(bool, __fastcall, ResumeThere, uint32_t title, const uint8_t* campaign) {
            if (ppOriginal_ResumeThere(title, campaign))
                return true;

            int squad = SquadSize();
            return campaign && Usable(title, squad) && CoopSave::Exists(SaveCampaign(campaign), squad, MinPlayers(squad));
        }

        DefDetourFunction(int64_t, __fastcall, ResumePressed, char* menu) {
            uint32_t title;
            std::memcpy(&title, menu + 76, sizeof(title));
            auto* campaign = reinterpret_cast<const uint8_t*>(menu + 80);
            int squad = SquadSize();
            if (!s_chosen.save && Usable(title, squad)) {
                if (auto save = CoopSave::Find(SaveCampaign(campaign), squad, MinPlayers(squad))) {
                    s_chosen = {save, title, campaign};
                    int64_t result = ppOriginal_ResumePressed(menu);
                    s_chosen = {};
                    return result;
                }
            }
            return ppOriginal_ResumePressed(menu);
        }

        DefDetourFunction(bool, __fastcall, ResumeCheck, void* ui, uint32_t title) {
            bool checked = ppOriginal_ResumeCheck(ui, title);
            if (!checked || s_launch || !s_chosen.save || s_chosen.title != title)
                return checked;

            s_launch = s_chosen.save;
            s_resume_build(ui, static_cast<int>(title), s_chosen.campaign);
            s_launch.reset();
            return false; // The launch is underway, so skip MCC's restart dialog.
        }

        DefDetourFunction(int64_t, __fastcall, CampaignLaunch, void* ui, uint8_t* request) {
            if (!WorkshopContent::Ready(ui, s_launch ? s_launch->head.map : request + 24))
                return 0;
            if (s_launch) {
                const auto& head = s_launch->head;
                std::memcpy(request, &head.skulls, sizeof(head.skulls));
                std::memcpy(request + 24, head.map, sizeof(head.map));
                request[40] = head.difficulty;
                std::memcpy(request + 44, &head.options56, sizeof(head.options56));
                std::memcpy(request + 48, &head.options64, sizeof(head.options64));
                request[53] = 0;
                Halo1::Entry::Resume::Arm(s_launch);
                LOG_INFO("[RS] resuming: {} players, {} machines, tick {}", int(head.players), int(head.machines), head.tick);
            }
            return ppOriginal_CampaignLaunch(ui, request);
        }

        struct Target {
            const AlphaRing::Offset* offset;
            void* detour;
            void** original;
            void* address = nullptr;
        };

        void Disable(Target* targets, size_t count) {
            for (size_t i = 0; i < count; ++i) {
                // Cancel queued enables too, and keep trampolines alive for any detour already running.
                MH_QueueDisableHook(targets[i].address);
                MH_DisableHook(targets[i].address);
            }
        }
    }

    void Initialize() {
        if (AlphaRing::Hook::IsWS())
            return;

        if (auto missing = s_offsets.Missing()) {
            LOG_WARNING("[Offsets] no {}: {} isn't in this build", s_offsets.Name(), missing->name);
            return;
        }

        auto base = reinterpret_cast<__int64>(GetModuleHandleW(nullptr));
        if (!base)
            return;

        s_party = reinterpret_cast<char**>(base + OFFSET_MCC_PV_PARTY);
        s_resume_build = reinterpret_cast<decltype(s_resume_build)>(base + OFFSET_MCC_PF_RESUME_BUILD);
        Target targets[] = {
            {&OFFSET_MCC_PF_RESUME_THERE, (void*)&ResumeThere, (void**)&ppOriginal_ResumeThere},
            {&OFFSET_MCC_PF_RESUME_PRESSED, (void*)&ResumePressed, (void**)&ppOriginal_ResumePressed},
            {&OFFSET_MCC_PF_RESUME_CHECK, (void*)&ResumeCheck, (void**)&ppOriginal_ResumeCheck},
            {&OFFSET_MCC_PF_CAMPAIGN_LAUNCH, (void*)&CampaignLaunch, (void**)&ppOriginal_CampaignLaunch},
        };

        size_t created = 0;
        for (auto& target : targets) {
            target.address = reinterpret_cast<void*>(base + *target.offset);
            MH_STATUS status = MH_CreateHook(target.address, target.detour, target.original);
            if (status != MH_OK) {
                LOG_WARNING("MCC: co-op resume menu failed to create hook for {} ({})", target.offset->name, int(status));
                Disable(targets, created);
                return;
            }
            ++created;
        }

        for (auto& target : targets) {
            MH_STATUS status = MH_QueueEnableHook(target.address);
            if (status != MH_OK) {
                LOG_WARNING("MCC: co-op resume menu failed to queue hook for {} ({})", target.offset->name, int(status));
                Disable(targets, created);
                return;
            }
        }

        MH_STATUS status = MH_ApplyQueued();
        if (status != MH_OK) {
            LOG_WARNING("MCC: co-op resume menu failed to apply hooks ({})", int(status));
            Disable(targets, created);
            return;
        }

        LOG_INFO("MCC: co-op resume menu installed");
    }
}
