#include "common/Update.h"

#include <Windows.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace DeltaRing {
    namespace {
#ifdef DELTARING_TEST_UPDATE
        ApplyStepHook g_step_hook;

        bool RunHook(ApplyStep step, bool after) noexcept {
            if (!g_step_hook)
                return true;
            try {
                return g_step_hook(step, after);
            } catch (...) {
                return false;
            }
        }
#else
        constexpr bool RunHook(ApplyStep, bool) noexcept { return true; }
#endif

        std::wstring JoinPath(const std::wstring& dir, const wchar_t* name) {
            if (dir.empty())
                return name;
            std::wstring out = dir;
            if (out.back() != L'\\' && out.back() != L'/')
                out.push_back(L'\\');
            out += name;
            return out;
        }

        bool FileExists(const std::wstring& path) noexcept {
            const DWORD attrs = GetFileAttributesW(path.c_str());
            return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
        }

        std::wstring CanonicalDir(const std::wstring& dir) {
            wchar_t buf[MAX_PATH]{};
            DWORD len = GetFullPathNameW(dir.c_str(), MAX_PATH, buf, nullptr);
            std::wstring out = (len > 0 && len < MAX_PATH) ? std::wstring(buf, len) : dir;
            while (out.size() > 3 && (out.back() == L'\\' || out.back() == L'/'))
                out.pop_back();
            for (auto& ch : out)
                ch = static_cast<wchar_t>(towlower(ch));
            return out;
        }

        std::wstring MakeMutexName(const wchar_t* kind, const std::wstring& dir) {
            const std::wstring canon = CanonicalDir(dir);
            uint8_t hash[kSha256Size]{};
            Sha256Bytes(canon.data(), canon.size() * sizeof(wchar_t), hash);
            const std::string hex = HexEncode(hash, 16);
            std::wstring name = L"Local\\DeltaRing-";
            name += kind;
            name += L"-";
            for (char c : hex)
                name.push_back(static_cast<wchar_t>(c));
            return name;
        }

        bool ReadFileBytes(const std::wstring& path, size_t max_bytes, std::string& out) noexcept {
            out.clear();
            try {
                HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                          nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
                if (file == INVALID_HANDLE_VALUE)
                    return false;

                LARGE_INTEGER li{};
                if (!GetFileSizeEx(file, &li) || li.QuadPart < 0 ||
                    static_cast<uint64_t>(li.QuadPart) > max_bytes) {
                    CloseHandle(file);
                    return false;
                }

                out.resize(static_cast<size_t>(li.QuadPart));
                size_t total = 0;
                bool ok = true;
                while (total < out.size()) {
                    const DWORD want = static_cast<DWORD>(
                        (std::min<size_t>)(out.size() - total, 64 * 1024));
                    DWORD read = 0;
                    if (!ReadFile(file, out.data() + total, want, &read, nullptr) || read == 0) {
                        ok = false;
                        break;
                    }
                    total += read;
                }
                CloseHandle(file);
                if (!ok)
                    out.clear();
                return ok;
            } catch (...) {
                out.clear();
                return false;
            }
        }

        bool LoadVerifiedManifest(const std::wstring& dir, Manifest& out) noexcept {
            out = {};
            std::string raw;
            if (!ReadFileBytes(JoinPath(dir, kManifestFileName), kMaxManifestBytes, raw))
                return false;
            return ParseAndVerifyManifest(raw, out) == ManifestError::Ok;
        }

        std::optional<Version> ComputeFloorVersion(const std::wstring& dir,
                                                   const Manifest* saved_manifest) noexcept {
            std::optional<Version> floor;
            if (saved_manifest)
                floor = saved_manifest->version;

            const std::wstring mod_path = JoinPath(dir, kModFileName);
            if (IsOurMod(mod_path)) {
                auto file_ver = ReadFileVersion(mod_path);
                if (file_ver && (!floor || *file_ver > *floor))
                    floor = *file_ver;
            }
            return floor;
        }

        bool WriteAllNew(const std::wstring& path, const void* data, size_t size,
                         HANDLE& out_handle) noexcept {
            out_handle = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                                     CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (out_handle == INVALID_HANDLE_VALUE) {
                out_handle = nullptr;
                return false;
            }

            const auto* p = static_cast<const uint8_t*>(data);
            size_t remaining = size;
            while (remaining > 0) {
                const DWORD chunk = static_cast<DWORD>((std::min<size_t>)(remaining, 1024 * 1024));
                DWORD written = 0;
                if (!WriteFile(out_handle, p, chunk, &written, nullptr) || written != chunk) {
                    CloseHandle(out_handle);
                    out_handle = nullptr;
                    DeleteFileW(path.c_str());
                    return false;
                }
                p += chunk;
                remaining -= chunk;
            }
            return true;
        }

        bool FlushAndClose(HANDLE& handle, const std::wstring& path) noexcept {
            const bool flushed = FlushFileBuffers(handle) != FALSE;
            CloseHandle(handle);
            handle = nullptr;
            if (!flushed)
                DeleteFileW(path.c_str());
            return flushed;
        }

        bool VerifyFileHashAndSize(const std::wstring& path, uint64_t expected_size,
                                   const uint8_t expected_sha256[kSha256Size]) noexcept {
            uint8_t actual[kSha256Size]{};
            uint64_t actual_size = 0;
            if (!Sha256File(path, actual, &actual_size))
                return false;
            return actual_size == expected_size &&
                   std::memcmp(actual, expected_sha256, kSha256Size) == 0;
        }

        void SetError(std::string* out_error, const char* msg) noexcept {
            if (!out_error)
                return;
            try {
                *out_error = msg;
            } catch (...) {
            }
        }
    }

    UpdateLock::UpdateLock(const std::wstring& dir) noexcept {
        try {
            const std::wstring name = MakeMutexName(L"update", dir);
            handle_ = CreateMutexW(nullptr, FALSE, name.c_str());
            if (!handle_)
                return;
            const DWORD wait = WaitForSingleObject(handle_, 0);
            acquired_ = (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED);
        } catch (...) {
            if (handle_) {
                CloseHandle(handle_);
                handle_ = nullptr;
            }
            acquired_ = false;
        }
    }

    UpdateLock::~UpdateLock() {
        if (handle_) {
            if (acquired_)
                ReleaseMutex(handle_);
            CloseHandle(handle_);
            handle_ = nullptr;
        }
    }

    FilesLock::FilesLock(const std::wstring& dir, uint32_t timeout_ms) noexcept {
        try {
            const std::wstring name = MakeMutexName(L"files", dir);
            handle_ = CreateMutexW(nullptr, FALSE, name.c_str());
            if (!handle_)
                return;
            const DWORD wait = WaitForSingleObject(handle_, timeout_ms);
            acquired_ = (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED);
        } catch (...) {
            if (handle_) {
                CloseHandle(handle_);
                handle_ = nullptr;
            }
            acquired_ = false;
        }
    }

    FilesLock::~FilesLock() {
        if (handle_) {
            if (acquired_)
                ReleaseMutex(handle_);
            CloseHandle(handle_);
            handle_ = nullptr;
        }
    }

    Installed Inspect(const std::wstring& dir) noexcept {
        Installed info{};
        try {
            const std::wstring mod_path = JoinPath(dir, kModFileName);
            const std::wstring loader_path = JoinPath(dir, kLoaderFileName);

            info.mod_present = FileExists(mod_path);
            info.loader_present = FileExists(loader_path);
            info.loader_ours = info.loader_present && IsOurLoader(loader_path);
            if (info.loader_ours)
                info.loader_version = ReadFileVersion(loader_path);

            Manifest saved{};
            const bool has_manifest = LoadVerifiedManifest(dir, saved);
            info.version = ComputeFloorVersion(dir, has_manifest ? &saved : nullptr);

            if (info.mod_present && has_manifest) {
                info.mod_matches = VerifyFileHashAndSize(mod_path, saved.mod.size, saved.mod.sha256);
            }
        } catch (...) {
        }
        return info;
    }

    bool Recover(const std::wstring& dir, std::string* out_error) noexcept {
        try {
            FilesLock lock(dir, 5000);
            if (!lock.acquired()) {
                SetError(out_error, "could not acquire files lock");
                return false;
            }

            const std::wstring mod = JoinPath(dir, kModFileName);
            const std::wstring mod_new = JoinPath(dir, kModNewFileName);
            const std::wstring mod_old = JoinPath(dir, kModOldFileName);
            const std::wstring man = JoinPath(dir, kManifestFileName);
            const std::wstring man_new = JoinPath(dir, kManifestNewFileName);
            const std::wstring man_old = JoinPath(dir, kManifestOldFileName);

            if (!FileExists(mod) && FileExists(mod_old)) {
                if (!MoveFileExW(mod_old.c_str(), mod.c_str(), MOVEFILE_WRITE_THROUGH)) {
                    SetError(out_error, "failed to restore DeltaRing.old");
                    return false;
                }
            }

            if (!FileExists(man) && FileExists(man_old)) {
                if (!MoveFileExW(man_old.c_str(), man.c_str(), MOVEFILE_WRITE_THROUGH)) {
                    SetError(out_error, "failed to restore deltaring.txt.old");
                    return false;
                }
            }

            if (FileExists(mod_new))
                DeleteFileW(mod_new.c_str());
            if (FileExists(man_new))
                DeleteFileW(man_new.c_str());

            // Delete backups only once the active mod is present and matches the signed manifest.
            if (FileExists(mod) && FileExists(man)) {
                Manifest saved{};
                if (LoadVerifiedManifest(dir, saved) &&
                    VerifyFileHashAndSize(mod, saved.mod.size, saved.mod.sha256)) {
                    if (FileExists(mod_old))
                        DeleteFileW(mod_old.c_str());
                    if (FileExists(man_old))
                        DeleteFileW(man_old.c_str());
                }
            }

            return true;
        } catch (...) {
            SetError(out_error, "unexpected exception in Recover");
            return false;
        }
    }

    FetchResult FetchLatest(const HttpOptions& options) noexcept {
        FetchResult result{};
        try {
            HttpOptions opts = options;
            if (opts.max_bytes > kMaxManifestBytes)
                opts.max_bytes = kMaxManifestBytes;

            const std::string url = GetBaseUrl() + "/latest/download/deltaring.txt";
            const HttpResult http = HttpGet(url, opts);
            if (!http.ok) {
                result.status = (http.status_code != 0) ? FetchStatus::HttpError
                                                        : FetchStatus::NetworkError;
                result.error = http.error;
                return result;
            }

            const std::string_view text(reinterpret_cast<const char*>(http.body.data()),
                                        http.body.size());
            const ManifestError err = ParseAndVerifyManifest(text, result.manifest);
            if (err != ManifestError::Ok) {
                result.status = (err == ManifestError::BadSignature) ? FetchStatus::BadSignature
                                                                     : FetchStatus::BadManifest;
                result.error = ManifestErrorString(err);
                return result;
            }

            result.ok = true;
            result.status = FetchStatus::Ok;
            return result;
        } catch (...) {
            result.status = FetchStatus::NetworkError;
            result.error = "unexpected exception in FetchLatest";
            return result;
        }
    }

    UpdateDecision CompareWithInstalled(const std::wstring& dir, const Manifest& manifest,
                                        std::optional<Version>* out_floor) noexcept {
        try {
            Manifest saved{};
            const bool has_manifest = LoadVerifiedManifest(dir, saved);
            const auto floor = ComputeFloorVersion(dir, has_manifest ? &saved : nullptr);
            if (out_floor)
                *out_floor = floor;

            if (!floor)
                return UpdateDecision::Update;
            if (manifest.version < *floor)
                return UpdateDecision::LocalNewer;
            if (manifest.version > *floor)
                return UpdateDecision::Update;

            const std::wstring mod_path = JoinPath(dir, kModFileName);
            if (FileExists(mod_path) &&
                VerifyFileHashAndSize(mod_path, manifest.mod.size, manifest.mod.sha256)) {
                return UpdateDecision::UpToDate;
            }
            return UpdateDecision::Repair;
        } catch (...) {
            return UpdateDecision::Repair;
        }
    }

    void KeepManifest(const std::wstring& dir, const Manifest& manifest) noexcept {
        try {
            FilesLock lock(dir, 5000);
            std::string saved;
            const std::wstring path = JoinPath(dir, kManifestFileName);
            if (!lock.acquired() || manifest.raw.empty() ||
                (ReadFileBytes(path, kMaxManifestBytes, saved) && saved == manifest.raw))
                return;
            if (!VerifyFileHashAndSize(JoinPath(dir, kModFileName), manifest.mod.size, manifest.mod.sha256))
                return;
            uint8_t hash[kSha256Size]{};
            if (Sha256Bytes(manifest.raw.data(), manifest.raw.size(), hash))
                ReplaceFileAtomic(path, manifest.raw.data(), manifest.raw.size(), hash);
        } catch (...) {
        }
    }

    DownloadResult Download(const Manifest& manifest, const ManifestFile& file,
                            const HttpOptions& options) noexcept {
        DownloadResult result{};
        try {
            if (file.size == 0 || file.size > kMaxAssetBytes || file.name.empty()) {
                result.error = "invalid manifest file entry";
                return result;
            }

            HttpOptions opts = options;
            opts.max_bytes = static_cast<size_t>(file.size);

            const std::string url = GetBaseUrl() + "/download/v" +
                                    FormatVersion(manifest.version) + "/" + file.name;
            HttpResult http = HttpGet(url, opts);
            if (!http.ok) {
                result.error = http.error;
                return result;
            }

            if (http.body.size() != file.size) {
                result.error = "downloaded size mismatch";
                return result;
            }

            uint8_t digest[kSha256Size]{};
            if (!Sha256Bytes(http.body.data(), http.body.size(), digest) ||
                std::memcmp(digest, file.sha256, kSha256Size) != 0) {
                result.error = "downloaded SHA-256 mismatch";
                return result;
            }

            result.ok = true;
            result.bytes = std::move(http.body);
            return result;
        } catch (...) {
            result.ok = false;
            result.bytes.clear();
            result.error = "unexpected exception in Download";
            return result;
        }
    }

    bool ReplaceFileAtomic(const std::wstring& target_path, const void* data, size_t size,
                           const uint8_t expected_sha256[kSha256Size], std::string* out_error,
                           const std::wstring& temp_suffix, const std::wstring& old_suffix) noexcept {
        try {
            if (target_path.empty() || (!data && size > 0) || !expected_sha256) {
                SetError(out_error, "invalid arguments");
                return false;
            }

            uint8_t mem_hash[kSha256Size]{};
            if (!Sha256Bytes(data, size, mem_hash) ||
                std::memcmp(mem_hash, expected_sha256, kSha256Size) != 0) {
                SetError(out_error, "input SHA-256 mismatch");
                return false;
            }

            const std::wstring temp_path = target_path + temp_suffix;
            const std::wstring old_path = target_path + old_suffix;

            if (FileExists(temp_path))
                DeleteFileW(temp_path.c_str());

            HANDLE handle = nullptr;
            if (!WriteAllNew(temp_path, data, size, handle)) {
                SetError(out_error, "failed to write staged file");
                return false;
            }
            if (!FlushAndClose(handle, temp_path)) {
                SetError(out_error, "failed to flush staged file");
                return false;
            }
            if (!VerifyFileHashAndSize(temp_path, size, expected_sha256)) {
                DeleteFileW(temp_path.c_str());
                SetError(out_error, "staged file verification failed");
                return false;
            }

            bool moved_old = false;
            if (FileExists(target_path)) {
                if (!MoveFileExW(target_path.c_str(), old_path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                    DeleteFileW(temp_path.c_str());
                    SetError(out_error, "failed to move existing file to backup");
                    return false;
                }
                moved_old = true;
            }

            if (!MoveFileExW(temp_path.c_str(), target_path.c_str(), MOVEFILE_WRITE_THROUGH)) {
                if (moved_old)
                    MoveFileExW(old_path.c_str(), target_path.c_str(), MOVEFILE_WRITE_THROUGH);
                DeleteFileW(temp_path.c_str());
                SetError(out_error, "failed to move staged file into place");
                return false;
            }

            return true;
        } catch (...) {
            SetError(out_error, "unexpected exception in ReplaceFileAtomic");
            return false;
        }
    }

    ApplyResult ApplyMod(const std::wstring& dir, const std::vector<uint8_t>& mod_bytes,
                         const Manifest& manifest) noexcept {
        ApplyResult result{};
        try {
            if (dir.empty() || manifest.raw.empty() || mod_bytes.size() != manifest.mod.size) {
                result.status = ApplyStatus::InvalidInput;
                result.error = "invalid mod bytes or manifest";
                return result;
            }

            uint8_t mod_hash[kSha256Size]{};
            if (!Sha256Bytes(mod_bytes.data(), mod_bytes.size(), mod_hash) ||
                std::memcmp(mod_hash, manifest.mod.sha256, kSha256Size) != 0) {
                result.status = ApplyStatus::HashMismatch;
                result.error = "mod SHA-256 mismatch";
                return result;
            }

            uint8_t man_hash[kSha256Size]{};
            if (!Sha256Bytes(manifest.raw.data(), manifest.raw.size(), man_hash)) {
                result.status = ApplyStatus::InvalidInput;
                result.error = "failed to hash manifest";
                return result;
            }

            FilesLock lock(dir, 5000);
            if (!lock.acquired()) {
                result.status = ApplyStatus::LockTimeout;
                result.error = "could not acquire files lock";
                return result;
            }

            std::string recover_err;
            if (!Recover(dir, &recover_err)) {
                result.status = ApplyStatus::SwapFailed;
                result.error = recover_err.empty() ? "recover failed" : recover_err;
                return result;
            }

            Manifest existing{};
            const bool has_existing = LoadVerifiedManifest(dir, existing);
            const auto floor = ComputeFloorVersion(dir, has_existing ? &existing : nullptr);
            if (floor && manifest.version < *floor) {
                result.status = ApplyStatus::DowngradeRefused;
                result.error = "manifest version is older than installed floor";
                return result;
            }

            const std::wstring mod_path = JoinPath(dir, kModFileName);
            const std::wstring mod_new = JoinPath(dir, kModNewFileName);
            const std::wstring mod_old = JoinPath(dir, kModOldFileName);
            const std::wstring man_path = JoinPath(dir, kManifestFileName);
            const std::wstring man_new = JoinPath(dir, kManifestNewFileName);
            const std::wstring man_old = JoinPath(dir, kManifestOldFileName);

            auto interrupted = [&]() {
                result.status = ApplyStatus::Interrupted;
                result.error = "interrupted by test hook";
                return result;
            };

            // Stage DeltaRing.new
            HANDLE mod_handle = nullptr;
            if (!RunHook(ApplyStep::WriteModNew, false)) {
                result.status = ApplyStatus::WriteFailed;
                result.error = "failed before WriteModNew";
                return result;
            }
            if (!WriteAllNew(mod_new, mod_bytes.data(), mod_bytes.size(), mod_handle)) {
                result.status = ApplyStatus::WriteFailed;
                result.error = "failed to write DeltaRing.new";
                return result;
            }
            if (!RunHook(ApplyStep::WriteModNew, true)) {
                CloseHandle(mod_handle);
                return interrupted();
            }

            // Flush DeltaRing.new
            if (!RunHook(ApplyStep::FlushModNew, false)) {
                CloseHandle(mod_handle);
                DeleteFileW(mod_new.c_str());
                result.status = ApplyStatus::WriteFailed;
                result.error = "failed before FlushModNew";
                return result;
            }
            if (!FlushAndClose(mod_handle, mod_new)) {
                result.status = ApplyStatus::WriteFailed;
                result.error = "failed to flush DeltaRing.new";
                return result;
            }
            if (!RunHook(ApplyStep::FlushModNew, true)) {
                return interrupted();
            }

            // Verify DeltaRing.new
            if (!RunHook(ApplyStep::VerifyModNew, false)) {
                DeleteFileW(mod_new.c_str());
                result.status = ApplyStatus::VerifyFailed;
                result.error = "failed before VerifyModNew";
                return result;
            }
            if (!VerifyFileHashAndSize(mod_new, manifest.mod.size, manifest.mod.sha256)) {
                DeleteFileW(mod_new.c_str());
                result.status = ApplyStatus::VerifyFailed;
                result.error = "DeltaRing.new hash verification failed";
                return result;
            }
            if (!RunHook(ApplyStep::VerifyModNew, true)) {
                return interrupted();
            }

            // Swap DeltaRing.dll -> DeltaRing.old
            bool moved_mod_old = false;
            if (FileExists(mod_path)) {
                if (!RunHook(ApplyStep::RenameModToOld, false)) {
                    DeleteFileW(mod_new.c_str());
                    result.status = ApplyStatus::SwapFailed;
                    result.error = "failed before RenameModToOld";
                    return result;
                }
                if (!MoveFileExW(mod_path.c_str(), mod_old.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                    DeleteFileW(mod_new.c_str());
                    result.status = ApplyStatus::SwapFailed;
                    result.error = "failed to rename DeltaRing.dll to DeltaRing.old";
                    return result;
                }
                moved_mod_old = true;
                if (!RunHook(ApplyStep::RenameModToOld, true)) {
                    return interrupted();
                }
            }

            // Swap DeltaRing.new -> DeltaRing.dll
            if (!RunHook(ApplyStep::RenameModNewToTarget, false)) {
                if (moved_mod_old)
                    MoveFileExW(mod_old.c_str(), mod_path.c_str(), MOVEFILE_WRITE_THROUGH);
                DeleteFileW(mod_new.c_str());
                result.status = ApplyStatus::SwapFailed;
                result.error = "failed before RenameModNewToTarget";
                return result;
            }
            if (!MoveFileExW(mod_new.c_str(), mod_path.c_str(), MOVEFILE_WRITE_THROUGH)) {
                if (moved_mod_old)
                    MoveFileExW(mod_old.c_str(), mod_path.c_str(), MOVEFILE_WRITE_THROUGH);
                DeleteFileW(mod_new.c_str());
                result.status = ApplyStatus::SwapFailed;
                result.error = "failed to rename DeltaRing.new to DeltaRing.dll";
                return result;
            }
            if (!RunHook(ApplyStep::RenameModNewToTarget, true)) {
                return interrupted();
            }

            // Stage deltaring.txt.new
            HANDLE man_handle = nullptr;
            if (!RunHook(ApplyStep::WriteManifestNew, false)) {
                result.status = ApplyStatus::ManifestFailed;
                result.error = "failed before WriteManifestNew";
                return result;
            }
            if (!WriteAllNew(man_new, manifest.raw.data(), manifest.raw.size(), man_handle)) {
                result.status = ApplyStatus::ManifestFailed;
                result.error = "failed to write deltaring.txt.new";
                return result;
            }
            if (!RunHook(ApplyStep::WriteManifestNew, true)) {
                CloseHandle(man_handle);
                return interrupted();
            }

            // Flush deltaring.txt.new
            if (!RunHook(ApplyStep::FlushManifestNew, false)) {
                CloseHandle(man_handle);
                DeleteFileW(man_new.c_str());
                result.status = ApplyStatus::ManifestFailed;
                result.error = "failed before FlushManifestNew";
                return result;
            }
            if (!FlushAndClose(man_handle, man_new)) {
                result.status = ApplyStatus::ManifestFailed;
                result.error = "failed to flush deltaring.txt.new";
                return result;
            }
            if (!RunHook(ApplyStep::FlushManifestNew, true)) {
                return interrupted();
            }

            // Verify deltaring.txt.new
            if (!RunHook(ApplyStep::VerifyManifestNew, false)) {
                DeleteFileW(man_new.c_str());
                result.status = ApplyStatus::ManifestFailed;
                result.error = "failed before VerifyManifestNew";
                return result;
            }
            if (!VerifyFileHashAndSize(man_new, manifest.raw.size(), man_hash)) {
                DeleteFileW(man_new.c_str());
                result.status = ApplyStatus::ManifestFailed;
                result.error = "deltaring.txt.new hash verification failed";
                return result;
            }
            if (!RunHook(ApplyStep::VerifyManifestNew, true)) {
                return interrupted();
            }

            // Swap deltaring.txt -> deltaring.txt.old
            bool moved_man_old = false;
            if (FileExists(man_path)) {
                if (!RunHook(ApplyStep::RenameManifestToOld, false)) {
                    DeleteFileW(man_new.c_str());
                    result.status = ApplyStatus::ManifestFailed;
                    result.error = "failed before RenameManifestToOld";
                    return result;
                }
                if (!MoveFileExW(man_path.c_str(), man_old.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                    DeleteFileW(man_new.c_str());
                    result.status = ApplyStatus::ManifestFailed;
                    result.error = "failed to rename deltaring.txt to deltaring.txt.old";
                    return result;
                }
                moved_man_old = true;
                if (!RunHook(ApplyStep::RenameManifestToOld, true)) {
                    return interrupted();
                }
            }

            // Swap deltaring.txt.new -> deltaring.txt
            if (!RunHook(ApplyStep::RenameManifestNewToTarget, false)) {
                if (moved_man_old)
                    MoveFileExW(man_old.c_str(), man_path.c_str(), MOVEFILE_WRITE_THROUGH);
                DeleteFileW(man_new.c_str());
                result.status = ApplyStatus::ManifestFailed;
                result.error = "failed before RenameManifestNewToTarget";
                return result;
            }
            if (!MoveFileExW(man_new.c_str(), man_path.c_str(), MOVEFILE_WRITE_THROUGH)) {
                if (moved_man_old)
                    MoveFileExW(man_old.c_str(), man_path.c_str(), MOVEFILE_WRITE_THROUGH);
                DeleteFileW(man_new.c_str());
                result.status = ApplyStatus::ManifestFailed;
                result.error = "failed to rename deltaring.txt.new to deltaring.txt";
                return result;
            }
            if (!RunHook(ApplyStep::RenameManifestNewToTarget, true)) {
                return interrupted();
            }

            result.ok = true;
            result.status = ApplyStatus::Ok;
            return result;
        } catch (...) {
            result.ok = false;
            result.status = ApplyStatus::WriteFailed;
            result.error = "unexpected exception in ApplyMod";
            return result;
        }
    }

#ifdef DELTARING_TEST_UPDATE
    void SetApplyStepHook(ApplyStepHook hook) noexcept {
        try {
            g_step_hook = std::move(hook);
        } catch (...) {
            g_step_hook = nullptr;
        }
    }
#endif
}
