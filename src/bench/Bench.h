#pragma once

#include <Windows.h>
#include <Xinput.h>

namespace AlphaRing::Bench {
    bool Enabled();                                 // decided once in AttachEarly
    void AttachEarly();                             // DllMain PROCESS_ATTACH, loader lock held
    bool Initialize();                              // end of the init thread
    DWORD WINAPI GetPadState(DWORD user, XINPUT_STATE* state) noexcept; // stands in for XInputGetState
}
