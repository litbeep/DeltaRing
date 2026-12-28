#pragma once

#include "common/Http.h"
#include "common/Manifest.h"

#include <cstdint>
#include <functional>
#include <string>

namespace DeltaRing::Setup {
    inline constexpr wchar_t kLoaderBackupPrefix[] = L"WTSAPI32.dll.before-deltaring";
    inline constexpr wchar_t kUpdateLogFileName[] = L"deltaring_update.log";

    struct InstallCallbacks {
        std::function<void(int percent, const std::wstring& status)> on_progress;
        std::function<void(const std::wstring& win64_dir)> on_first_install_exclusion_offer;
        std::function<void(bool swapping)> on_swap_state;
    };

    struct UninstallCallbacks {
        std::function<void(int percent, const std::wstring& status)> on_progress;
        std::function<bool()> on_confirm;
        std::function<void(const std::wstring& win64_dir)> on_remove_exclusion_offer;
    };

    struct OperationResult {
        bool ok = false;
        bool cancelled = false;
        bool backed_up_foreign_loader = false;
        bool restored_backup = false;
        std::wstring backup_path;
        std::wstring message;
    };

    // Checks whether a manifest's loader file hash/size matches what is currently on disk.
    bool DoesLoaderMatchManifest(const std::wstring& win64_dir, const Manifest& manifest) noexcept;

    // Picks the next unused backup name:
    //   WTSAPI32.dll.before-deltaring, WTSAPI32.dll.before-deltaring.2, .3, ...
    std::wstring NextBackupFilePath(const std::wstring& win64_dir);

    // Returns the newest existing WTSAPI32.dll.before-deltaring* backup path, or empty string.
    std::wstring FindNewestBackup(const std::wstring& win64_dir);

    // Performs Install, Update, or Repair following the strict order:
    //   game not running -> [first install only] exclusion offer -> Recover ->
    //   download both differing files verified -> back up foreign WTSAPI32.dll ->
    //   ApplyMod (or KeepManifest) -> ReplaceFileAtomic(loader) -> clean loader .old/.new ->
    //   after post_check_delay_ms verify both files are still present and match manifest.
    OperationResult InstallOrUpdate(const std::wstring& win64_dir, const Manifest& manifest,
                                    bool is_first_install,
                                    const InstallCallbacks& callbacks = {},
                                    const HttpOptions& http_options = {},
                                    uint32_t post_check_delay_ms = 1000) noexcept;

    // Performs Uninstall:
    //   game not running -> ask once -> delete only our files (loader first, mod last) ->
    //   restore newest backup -> offer to remove exclusions if recorded.
    OperationResult Uninstall(const std::wstring& win64_dir,
                              const UninstallCallbacks& callbacks = {}) noexcept;
}
