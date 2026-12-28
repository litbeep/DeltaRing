#include "installer/Install.h"
#include "installer/Exclusion.h"
#include "installer/Game.h"

#include "common/Signature.h"
#include "common/Update.h"

#include <Windows.h>

#include <algorithm>
#include <cstring>
#include <cwctype>
#include <string>
#include <vector>

namespace DeltaRing::Setup {
    namespace {
        bool FileExists(const std::wstring& path) noexcept {
            const DWORD attrs = GetFileAttributesW(path.c_str());
            return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
        }

        bool VerifyFileMatches(const std::wstring& path, uint64_t expected_size,
                               const uint8_t expected_sha256[kSha256Size]) noexcept {
            uint8_t digest[kSha256Size]{};
            uint64_t actual_size = 0;
            if (!Sha256File(path, digest, &actual_size))
                return false;
            return actual_size == expected_size &&
                   std::memcmp(digest, expected_sha256, kSha256Size) == 0;
        }

        std::wstring ErrorMessageFromWin32(DWORD err, const std::wstring& fallback) {
            if (err == ERROR_ACCESS_DENIED)
                return L"Permission denied writing to the game folder. Check folder permissions and try again.";
            if (err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION)
                return L"A DeltaRing file is currently in use. Close the game and try again.";
            return fallback;
        }

        std::wstring Utf8ToWide(const std::string& s) {
            if (s.empty())
                return {};
            const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
            if (n <= 0)
                return {};
            std::wstring out(static_cast<size_t>(n), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
            return out;
        }

        bool ReadAllFileBytes(const std::wstring& path, size_t max_bytes, std::string& out) noexcept {
            out.clear();
            HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (h == INVALID_HANDLE_VALUE)
                return false;
            LARGE_INTEGER li{};
            if (!GetFileSizeEx(h, &li) || li.QuadPart <= 0 ||
                static_cast<uint64_t>(li.QuadPart) > max_bytes) {
                CloseHandle(h);
                return false;
            }
            out.resize(static_cast<size_t>(li.QuadPart));
            DWORD read = 0;
            const bool ok = ReadFile(h, out.data(), static_cast<DWORD>(out.size()), &read, nullptr) != FALSE;
            CloseHandle(h);
            if (!ok || read != out.size()) {
                out.clear();
                return false;
            }
            return true;
        }

        int ParseBackupSuffixNumber(std::wstring_view filename) noexcept {
            const std::wstring_view prefix = kLoaderBackupPrefix;
            if (filename.size() < prefix.size())
                return -1;
            for (size_t i = 0; i < prefix.size(); ++i) {
                if (std::towlower(filename[i]) != std::towlower(prefix[i]))
                    return -1;
            }
            const std::wstring_view rest = filename.substr(prefix.size());
            if (rest.empty())
                return 1;
            if (rest[0] != L'.' || rest.size() < 2)
                return -1;
            int value = 0;
            for (size_t i = 1; i < rest.size(); ++i) {
                if (rest[i] < L'0' || rest[i] > L'9')
                    return -1;
                value = value * 10 + static_cast<int>(rest[i] - L'0');
            }
            return value >= 2 ? value : -1;
        }

        void Report(const InstallCallbacks& cb, int pct, const std::wstring& text) {
            if (cb.on_progress)
                cb.on_progress(pct, text);
        }

        void Report(const UninstallCallbacks& cb, int pct, const std::wstring& text) {
            if (cb.on_progress)
                cb.on_progress(pct, text);
        }

        void SetSwapping(const InstallCallbacks& cb, bool swapping) {
            if (cb.on_swap_state)
                cb.on_swap_state(swapping);
        }

        bool DeleteFileIfExists(const std::wstring& path, DWORD& out_error) noexcept {
            out_error = 0;
            if (!FileExists(path))
                return true;
            if (DeleteFileW(path.c_str()))
                return true;
            out_error = GetLastError();
            return false;
        }
    }

    bool DoesLoaderMatchManifest(const std::wstring& win64_dir, const Manifest& manifest) noexcept {
        const std::wstring loader_path = JoinPath(win64_dir, kLoaderFileName);
        if (!FileExists(loader_path) || !IsOurLoader(loader_path))
            return false;
        return VerifyFileMatches(loader_path, manifest.loader.size, manifest.loader.sha256);
    }

    std::wstring NextBackupFilePath(const std::wstring& win64_dir) {
        const std::wstring first = JoinPath(win64_dir, kLoaderBackupPrefix);
        if (!FileExists(first))
            return first;
        for (int n = 2; n < 10000; ++n) {
            const std::wstring candidate = first + L"." + std::to_wstring(n);
            if (!FileExists(candidate))
                return candidate;
        }
        return first + L".bak";
    }

    std::wstring FindNewestBackup(const std::wstring& win64_dir) {
        const std::wstring pattern = JoinPath(win64_dir, std::wstring(kLoaderBackupPrefix) + L"*");
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE)
            return {};

        std::wstring best_name;
        int best_num = -1;
        FILETIME best_time{};

        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
                continue;
            const int num = ParseBackupSuffixNumber(fd.cFileName);
            if (num < 0)
                continue;

            bool better = false;
            if (best_name.empty()) {
                better = true;
            } else if (num > best_num) {
                better = true;
            } else if (num == best_num && CompareFileTime(&fd.ftLastWriteTime, &best_time) > 0) {
                better = true;
            }
            if (better) {
                best_name = fd.cFileName;
                best_num = num;
                best_time = fd.ftLastWriteTime;
            }
        } while (FindNextFileW(h, &fd));

        FindClose(h);
        return best_name.empty() ? std::wstring{} : JoinPath(win64_dir, best_name);
    }

    OperationResult InstallOrUpdate(const std::wstring& win64_dir, const Manifest& manifest,
                                    bool is_first_install,
                                    const InstallCallbacks& callbacks,
                                    const HttpOptions& http_options,
                                    uint32_t post_check_delay_ms) noexcept {
        OperationResult result{};
        try {
            if (win64_dir.empty()) {
                result.message = L"Game folder isn't set. Choose your MCC folder first.";
                return result;
            }

            UpdateLock update_lock(win64_dir);
            if (!update_lock.acquired()) {
                result.message = L"Another DeltaRing Setup or an update is running. Try again in a moment.";
                return result;
            }

            Report(callbacks, 5, L"Checking if the game is running...");
            if (IsGameRunningFromDir(win64_dir)) {
                result.message = L"Halo: MCC is currently running from this folder. Close the game and try again.";
                return result;
            }

            // Exclusion offer happens on first install only, before any file is written.
            if (is_first_install && callbacks.on_first_install_exclusion_offer) {
                Report(callbacks, 10, L"Checking Windows Security exclusion...");
                callbacks.on_first_install_exclusion_offer(win64_dir);
            }

            Report(callbacks, 15, L"Checking existing files...");
            std::string recover_err;
            if (!Recover(win64_dir, &recover_err)) {
                result.message = L"Couldn't recover interrupted DeltaRing files. Check folder permissions and try again.";
                return result;
            }

            const std::wstring mod_path = JoinPath(win64_dir, kModFileName);
            const std::wstring loader_path = JoinPath(win64_dir, kLoaderFileName);
            const std::wstring man_path = JoinPath(win64_dir, kManifestFileName);

            const bool need_mod = !FileExists(mod_path) ||
                                  !VerifyFileMatches(mod_path, manifest.mod.size, manifest.mod.sha256);
            const bool need_loader = !DoesLoaderMatchManifest(win64_dir, manifest);

            std::vector<uint8_t> mod_bytes;
            std::vector<uint8_t> loader_bytes;

            // Download BOTH files that differ, verified, BEFORE the first write.
            if (need_mod) {
                Report(callbacks, 25, L"Downloading DeltaRing.dll...");
                auto dl = Download(manifest, manifest.mod, http_options);
                if (!dl.ok) {
                    result.message = L"Couldn't download DeltaRing.dll. Check your connection and try again.";
                    return result;
                }
                mod_bytes = std::move(dl.bytes);
            }

            if (need_loader) {
                Report(callbacks, 45, L"Downloading loader (WTSAPI32.dll)...");
                auto dl = Download(manifest, manifest.loader, http_options);
                if (!dl.ok) {
                    result.message = L"Couldn't download the DeltaRing loader. Check your connection and try again.";
                    return result;
                }
                loader_bytes = std::move(dl.bytes);
            }

            // Re-check right before the first write in case the game launched during download.
            if (IsGameRunningFromDir(win64_dir)) {
                result.message = L"Halo: MCC is currently running from this folder. Close the game and try again.";
                return result;
            }

            // Enter atomic swap phase (closing the window waits for this).
            SetSwapping(callbacks, true);
            struct SwapGuard {
                const InstallCallbacks& cb;
                ~SwapGuard() { SetSwapping(cb, false); }
            } swap_guard{callbacks};

            // Back up a foreign WTSAPI32.dll before replacing it.
            const bool had_foreign_loader = FileExists(loader_path) && !IsOurLoader(loader_path);
            if (had_foreign_loader) {
                Report(callbacks, 60, L"Backing up existing WTSAPI32.dll...");
                const std::wstring backup_path = NextBackupFilePath(win64_dir);
                if (!CopyFileW(loader_path.c_str(), backup_path.c_str(), TRUE)) {
                    const DWORD err = GetLastError();
                    result.message = ErrorMessageFromWin32(
                        err, L"Couldn't back up the existing WTSAPI32.dll. Close the game and try again.");
                    return result;
                }
                result.backed_up_foreign_loader = true;
                result.backup_path = backup_path;
            }

            // Order matters: mod first, loader last.
            bool wrote_mod_on_first_install = false;
            if (need_mod) {
                Report(callbacks, 70, L"Installing DeltaRing.dll...");
                const ApplyResult apply = ApplyMod(win64_dir, mod_bytes, manifest);
                if (!apply.ok) {
                    if (result.backed_up_foreign_loader && !result.backup_path.empty())
                        DeleteFileW(result.backup_path.c_str());
                    result.message = L"Couldn't install DeltaRing.dll: " +
                                     (apply.error.empty() ? L"write failed." : Utf8ToWide(apply.error)) +
                                     L" Check folder permissions and try again.";
                    return result;
                }
                wrote_mod_on_first_install = is_first_install;
            } else {
                KeepManifest(win64_dir, manifest);
            }

            if (need_loader) {
                Report(callbacks, 85, L"Installing loader (WTSAPI32.dll)...");
                std::string loader_err;
                const bool ok = ReplaceFileAtomic(loader_path, loader_bytes.data(), loader_bytes.size(),
                                                  manifest.loader.sha256, &loader_err, L".new", L".old");
                if (!ok) {
                    const DWORD last_err = GetLastError();
                    // On a first install, roll back the mod and restore any backup.
                    if (is_first_install) {
                        if (wrote_mod_on_first_install) {
                            DeleteFileW(mod_path.c_str());
                            DeleteFileW(JoinPath(win64_dir, kModOldFileName).c_str());
                            DeleteFileW(JoinPath(win64_dir, kModNewFileName).c_str());
                            DeleteFileW(man_path.c_str());
                            DeleteFileW(JoinPath(win64_dir, kManifestOldFileName).c_str());
                            DeleteFileW(JoinPath(win64_dir, kManifestNewFileName).c_str());
                        }
                        if (result.backed_up_foreign_loader && !result.backup_path.empty()) {
                            MoveFileExW(result.backup_path.c_str(), loader_path.c_str(),
                                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
                            result.restored_backup = true;
                        }
                    }
                    result.message = ErrorMessageFromWin32(
                        last_err, L"Couldn't install WTSAPI32.dll. Close the game, check permissions, and try again.");
                    return result;
                }
            }

            // Clean up loader .old / .new leftovers.
            const std::wstring loader_old = loader_path + L".old";
            const std::wstring loader_new = loader_path + L".new";
            if (FileExists(loader_old))
                DeleteFileW(loader_old.c_str());
            if (FileExists(loader_new))
                DeleteFileW(loader_new.c_str());

            // Let Recover remove DeltaRing.old / deltaring.txt.old now that active files match.
            Recover(win64_dir);

            // Wait briefly and verify both files are still present and match (antivirus check).
            if (post_check_delay_ms > 0) {
                Report(callbacks, 93, L"Verifying installed files...");
                Sleep(post_check_delay_ms);
            }

            const bool mod_ok = FileExists(mod_path) &&
                                VerifyFileMatches(mod_path, manifest.mod.size, manifest.mod.sha256);
            const bool loader_ok = DoesLoaderMatchManifest(win64_dir, manifest);
            if (!mod_ok || !loader_ok) {
                result.message = L"Windows Security or another antivirus probably removed DeltaRing files. "
                                 L"Add an exclusion and click Repair.";
                return result;
            }

            Report(callbacks, 100, L"Done.");
            result.ok = true;
            const std::string ver = FormatVersion(manifest.version);
            result.message = L"DeltaRing " + std::wstring(ver.begin(), ver.end()) + L" is installed.";
            if (result.backed_up_foreign_loader) {
                result.message += L" Your previous WTSAPI32.dll was backed up.";
            }
            return result;
        } catch (...) {
            result.message = L"An unexpected error occurred during installation. Try again.";
            return result;
        }
    }

    OperationResult Uninstall(const std::wstring& win64_dir,
                              const UninstallCallbacks& callbacks) noexcept {
        OperationResult result{};
        try {
            if (win64_dir.empty()) {
                result.message = L"Game folder isn't set. Choose your MCC folder first.";
                return result;
            }

            UpdateLock update_lock(win64_dir);
            if (!update_lock.acquired()) {
                result.message = L"Another DeltaRing Setup or an update is running. Try again in a moment.";
                return result;
            }

            Report(callbacks, 10, L"Checking if the game is running...");
            if (IsGameRunningFromDir(win64_dir)) {
                result.message = L"Halo: MCC is currently running from this folder. Close the game and try again.";
                return result;
            }

            if (callbacks.on_confirm && !callbacks.on_confirm()) {
                result.cancelled = true;
                result.message = L"Uninstall cancelled.";
                return result;
            }

            FilesLock lock(win64_dir, 5000);
            if (!lock.acquired()) {
                result.message = L"Couldn't acquire the DeltaRing file lock. Close the game and try again.";
                return result;
            }

            // Re-check right before the first write in case the game launched during confirmation.
            if (IsGameRunningFromDir(win64_dir)) {
                result.message = L"Halo: MCC is currently running from this folder. Close the game and try again.";
                return result;
            }

            const std::wstring loader_path = JoinPath(win64_dir, kLoaderFileName);
            const std::wstring mod_path = JoinPath(win64_dir, kModFileName);
            const std::wstring man_path = JoinPath(win64_dir, kManifestFileName);

            // Check whether DeltaRing.dll matches saved manifest before deleting manifest.
            bool mod_matches_saved = false;
            std::string man_raw;
            if (ReadAllFileBytes(man_path, kMaxManifestBytes, man_raw)) {
                Manifest saved{};
                if (ParseAndVerifyManifest(man_raw, saved) == ManifestError::Ok && FileExists(mod_path)) {
                    mod_matches_saved = VerifyFileMatches(mod_path, saved.mod.size, saved.mod.sha256);
                }
            }

            // Order matters: loader first, mod last.
            Report(callbacks, 30, L"Removing DeltaRing loader...");
            DWORD err = 0;
            if (FileExists(loader_path) && IsOurLoader(loader_path)) {
                if (!DeleteFileIfExists(loader_path, err)) {
                    result.message = ErrorMessageFromWin32(
                        err, L"Couldn't remove WTSAPI32.dll. Close the game and try again.");
                    return result;
                }
            }
            DeleteFileIfExists(loader_path + L".old", err);
            DeleteFileIfExists(loader_path + L".new", err);

            Report(callbacks, 55, L"Removing DeltaRing.dll...");
            if (FileExists(mod_path) && (IsOurMod(mod_path) || mod_matches_saved)) {
                if (!DeleteFileIfExists(mod_path, err)) {
                    result.message = ErrorMessageFromWin32(
                        err, L"Couldn't remove DeltaRing.dll. Close the game and try again.");
                    return result;
                }
            }
            DeleteFileIfExists(JoinPath(win64_dir, kModOldFileName), err);
            DeleteFileIfExists(JoinPath(win64_dir, kModNewFileName), err);

            Report(callbacks, 75, L"Cleaning up DeltaRing files...");
            DeleteFileIfExists(man_path, err);
            DeleteFileIfExists(JoinPath(win64_dir, kManifestOldFileName), err);
            DeleteFileIfExists(JoinPath(win64_dir, kManifestNewFileName), err);
            DeleteFileIfExists(JoinPath(win64_dir, kUpdateLogFileName), err);

            // Restore newest backup WTSAPI32.dll.before-deltaring* if loader slot is now free.
            std::wstring backup_restore_error;
            const std::wstring newest_backup = FindNewestBackup(win64_dir);
            if (!newest_backup.empty() && !FileExists(loader_path)) {
                Report(callbacks, 85, L"Restoring previous WTSAPI32.dll...");
                if (MoveFileExW(newest_backup.c_str(), loader_path.c_str(), MOVEFILE_WRITE_THROUGH)) {
                    result.restored_backup = true;
                    result.backup_path = newest_backup;
                } else {
                    const size_t sep = newest_backup.find_last_of(L"\\/");
                    const std::wstring backup_name = (sep == std::wstring::npos)
                        ? newest_backup
                        : newest_backup.substr(sep + 1);
                    backup_restore_error = L" Couldn't restore backup " + backup_name + L".";
                }
            }

            if (HasRecordedExclusions(win64_dir) && callbacks.on_remove_exclusion_offer) {
                Report(callbacks, 92, L"Checking Windows Security exclusion...");
                callbacks.on_remove_exclusion_offer(win64_dir);
            }

            Report(callbacks, 100, L"DeltaRing has been removed.");
            result.ok = true;
            result.message = L"DeltaRing was uninstalled. Your settings and saves stay.";
            if (result.restored_backup)
                result.message += L" Your previous WTSAPI32.dll was restored.";
            else if (!backup_restore_error.empty())
                result.message += backup_restore_error;
            return result;
        } catch (...) {
            result.message = L"An unexpected error occurred during uninstall. Try again.";
            return result;
        }
    }
}
