#pragma once

#include "common/Http.h"
#include "common/Manifest.h"
#include "common/Signature.h"
#include "common/Version.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace DeltaRing {
    inline constexpr wchar_t kLoaderFileName[] = L"WTSAPI32.dll";
    inline constexpr wchar_t kModFileName[] = L"DeltaRing.dll";
    inline constexpr wchar_t kModNewFileName[] = L"DeltaRing.new";
    inline constexpr wchar_t kModOldFileName[] = L"DeltaRing.old";
    inline constexpr wchar_t kManifestFileName[] = L"deltaring.txt";
    inline constexpr wchar_t kManifestNewFileName[] = L"deltaring.txt.new";
    inline constexpr wchar_t kManifestOldFileName[] = L"deltaring.txt.old";

    // Non-blocking mutex held by the single process checking and downloading updates.
    class UpdateLock {
    public:
        explicit UpdateLock(const std::wstring& dir) noexcept;
        ~UpdateLock();
        UpdateLock(const UpdateLock&) = delete;
        UpdateLock& operator=(const UpdateLock&) = delete;
        bool acquired() const noexcept { return acquired_; }

    private:
        void* handle_ = nullptr;
        bool acquired_ = false;
    };

    // Short-lived mutex held only around Recover, file swap, manifest save, and LoadLibrary.
    class FilesLock {
    public:
        explicit FilesLock(const std::wstring& dir, uint32_t timeout_ms = 5000) noexcept;
        ~FilesLock();
        FilesLock(const FilesLock&) = delete;
        FilesLock& operator=(const FilesLock&) = delete;
        bool acquired() const noexcept { return acquired_; }

    private:
        void* handle_ = nullptr;
        bool acquired_ = false;
    };

    struct Installed {
        std::optional<Version> version;
        bool mod_present = false;
        bool loader_present = false;
        bool loader_ours = false;
        std::optional<Version> loader_version; // only of our own loader
        bool mod_matches = false;
    };

    Installed Inspect(const std::wstring& dir) noexcept;

    // Restores missing target from .old, deletes leftover .new, and deletes .old only when
    // DeltaRing.dll is present and matches the saved manifest.
    bool Recover(const std::wstring& dir, std::string* out_error = nullptr) noexcept;

    enum class FetchStatus {
        Ok = 0,
        NetworkError,
        HttpError,
        BadManifest,
        BadSignature,
    };

    struct FetchResult {
        bool ok = false;
        FetchStatus status = FetchStatus::NetworkError;
        Manifest manifest;
        std::string error;
    };

    FetchResult FetchLatest(const HttpOptions& options = {}) noexcept;

    enum class UpdateDecision {
        UpToDate = 0,
        Update,
        Repair,
        LocalNewer,
    };

    UpdateDecision CompareWithInstalled(const std::wstring& dir, const Manifest& manifest,
                                        std::optional<Version>* out_floor = nullptr) noexcept;

    // For an installed DeltaRing.dll that already is the manifest's: an update cut off after the swap left the old list behind.
    void KeepManifest(const std::wstring& dir, const Manifest& manifest) noexcept;

    struct DownloadResult {
        bool ok = false;
        std::vector<uint8_t> bytes;
        std::string error;
    };

    DownloadResult Download(const Manifest& manifest, const ManifestFile& file,
                            const HttpOptions& options = {}) noexcept;

    enum class ApplyStatus {
        Ok = 0,
        LockTimeout,
        InvalidInput,
        HashMismatch,
        DowngradeRefused,
        WriteFailed,
        VerifyFailed,
        SwapFailed,
        ManifestFailed,
        Interrupted,
    };

    struct ApplyResult {
        bool ok = false;
        ApplyStatus status = ApplyStatus::WriteFailed;
        std::string error;
    };

    // Stages bytes to an exclusively created temp file, flushes, re-reads and verifies SHA-256,
    // renames existing target to old, then renames temp to target with write-through.
    // Rolls back if the final rename fails. Caller should hold FilesLock when coordinating.
    bool ReplaceFileAtomic(const std::wstring& target_path, const void* data, size_t size,
                           const uint8_t expected_sha256[kSha256Size],
                           std::string* out_error = nullptr,
                           const std::wstring& temp_suffix = L".new",
                           const std::wstring& old_suffix = L".old") noexcept;

    // Replaces DeltaRing.dll and deltaring.txt atomically under FilesLock.
    // Leaves DeltaRing.old on disk; only Recover deletes .old after verifying.
    ApplyResult ApplyMod(const std::wstring& dir, const std::vector<uint8_t>& mod_bytes,
                         const Manifest& manifest) noexcept;

    // ApplyMod's disk steps, in order.
    enum class ApplyStep {
        WriteModNew = 0,
        FlushModNew,
        VerifyModNew,
        RenameModToOld,
        RenameModNewToTarget,
        WriteManifestNew,
        FlushManifestNew,
        VerifyManifestNew,
        RenameManifestToOld,
        RenameManifestNewToTarget,
    };

#ifdef DELTARING_TEST_UPDATE
    // Called before (after=false) and after (after=true) each disk step in ApplyMod.
    // Returning false before aborts with rollback; returning false after simulates a crash
    // immediately after that step (no rollback, so Recover can be verified).
    using ApplyStepHook = std::function<bool(ApplyStep step, bool after)>;
    void SetApplyStepHook(ApplyStepHook hook) noexcept;
#endif
}
