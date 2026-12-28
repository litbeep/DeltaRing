#pragma once

#include <Windows.h>

#include <string>

namespace DeltaRing::Setup {
    struct WindowOptions {
        std::wstring game_dir_override;
        std::wstring shot_path;
    };

    int RunSetupWindow(HINSTANCE instance, int show_cmd, const WindowOptions& options);
}
