#pragma once

#include "common/Update.h"
#include "common/Version.h"

#include <optional>
#include <string>

namespace DeltaRing::Setup {
    enum class UiAction {
        None = 0,
        Install,
        Update,
        Repair,
        Uninstall,
        Retry,
    };

    struct StateInput {
        bool game_found = false;
        bool game_is_store = false;
        bool installed = false;
        std::optional<Version> installed_version;
        bool files_ok = true;
        bool loader_matches_manifest = true;
        bool loader_older = false; // from an earlier release: the automatic update never replaces it
        bool checking = false;
        bool busy = false;
        bool latest_known = false;
        Version latest_version{};
        std::wstring offline_reason;
    };

    struct UiState {
        std::wstring button_label;
        bool button_enabled = false;
        UiAction action = UiAction::None;
        std::wstring status_text;
    };

    // Foreign WTSAPI32.dll without DeltaRing.dll does not count as installed.
    bool IsDeltaRingInstalled(const Installed& info) noexcept;

    // Pure function computing the primary button and status line.
    UiState ComputeUiState(const StateInput& input);
}
