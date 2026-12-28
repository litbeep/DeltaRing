#include "installer/State.h"

namespace DeltaRing::Setup {
    namespace {
        std::wstring WideVersion(const Version& v) {
            const std::string s = FormatVersion(v);
            return std::wstring(s.begin(), s.end());
        }
    }

    bool IsDeltaRingInstalled(const Installed& info) noexcept {
        return info.mod_present || info.loader_ours;
    }

    UiState ComputeUiState(const StateInput& input) {
        UiState out{};

        if (!input.game_found) {
            out.button_label = L"Install";
            out.button_enabled = false;
            out.action = UiAction::None;
            out.status_text = input.game_is_store
                ? L"The Microsoft Store edition isn't supported. Choose the Steam installation."
                : L"Halo: The Master Chief Collection wasn't found";
            return out;
        }

        if (input.busy) {
            out.button_label = L"Working...";
            out.button_enabled = false;
            out.action = UiAction::None;
            out.status_text = L"Working...";
            return out;
        }

        if (input.checking) {
            out.button_label = L"Checking...";
            out.button_enabled = false;
            out.action = UiAction::None;
            out.status_text = L"Checking for the latest version...";
            return out;
        }

        if (input.installed) {
            if (!input.latest_known) {
                out.button_label = L"Uninstall";
                out.button_enabled = true;
                out.action = UiAction::Uninstall;
                out.status_text = input.offline_reason.empty()
                    ? L"Couldn't check for updates. You can still uninstall DeltaRing."
                    : input.offline_reason;
                return out;
            }

            if (input.installed_version && *input.installed_version > input.latest_version) {
                out.button_label = L"Uninstall";
                out.button_enabled = true;
                out.action = UiAction::Uninstall;
                out.status_text = L"Up to date (newer local version installed).";
                return out;
            }

            if (!input.installed_version || *input.installed_version < input.latest_version) {
                const std::wstring ver = WideVersion(input.latest_version);
                out.button_label = L"Update to " + ver;
                out.button_enabled = true;
                out.action = UiAction::Update;
                out.status_text = L"Update " + ver + L" is available.";
                return out;
            }

            if (!input.files_ok || !input.loader_matches_manifest) {
                out.button_label = L"Repair";
                out.button_enabled = true;
                out.action = UiAction::Repair;
                out.status_text = input.files_ok && input.loader_older
                    ? L"DeltaRing works. Its loader is from an earlier release. Click Repair to update it."
                    : L"Some DeltaRing files are missing or don't match this release.";
                return out;
            }

            out.button_label = L"Uninstall";
            out.button_enabled = true;
            out.action = UiAction::Uninstall;
            out.status_text = L"DeltaRing is up to date.";
            return out;
        }

        // Not installed
        if (!input.latest_known) {
            out.button_label = L"Try again";
            out.button_enabled = true;
            out.action = UiAction::Retry;
            out.status_text = input.offline_reason.empty()
                ? L"Offline: couldn't reach GitHub to check the latest version."
                : input.offline_reason;
            return out;
        }

        out.button_label = L"Install";
        out.button_enabled = true;
        out.action = UiAction::Install;
        out.status_text = L"Ready to install DeltaRing " + WideVersion(input.latest_version) + L".";
        return out;
    }
}
