#include "halo1.h"

#include "mcc/CGameGlobal.h"
#include "mcc/splitscreen/Splitscreen.h"

#include <cstdint>
#include <cstring>

namespace Halo1::Entry::Graphics {
    void ResetOnline() { MCC::Splitscreen::SetOnlineMission(false); }
    const bool s_reset_online = (Halo1EntrySet()->on_remove(&ResetOnline), true);

    Halo1Entry(entry, OFFSET_HALO1_PF_GAME_START, __int64, detour, void* self, void* manager, unsigned char* game_options, void* a4) {
        bool online = false;
        if (game_options) {
            uint32_t mode = 0, machines = 0;
            std::memcpy(&mode, game_options + 12, sizeof(mode));
            std::memcpy(&machines, game_options + 232, sizeof(machines));
            online = (mode == 1 && machines >= 2);
        }
        MCC::Splitscreen::SetOnlineMission(online);
        uintptr_t base = static_cast<uintptr_t>(entry.m_target - entry.m_offset);
        Resume::Start(base, game_options, online);
        NextMission::Start(entry.m_target - entry.m_offset, online);
        MCC::Splitscreen::ClassicGraphicsScope classic(game_options, CGameGlobal::Halo1);
        HotJoin::Start(!online && MCC::Splitscreen::HotJoinOn());
        return ((detour_t)entry.m_pOriginal)(self, manager, game_options, a4);
    }
}
