#include "common/Http.h"
#include "common/Manifest.h"
#include "common/Signature.h"
#include "common/Update.h"
#include "common/Version.h"
#include "loader/Log.h"
#include "loader/Window.h"

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

namespace {
    constexpr wchar_t kTargetExeName[] = L"MCC-Win64-Shipping.exe";
    constexpr size_t kPatchSize = 14;
    // WinHTTP reports a request as sent only when the answer begins, so these cover the server's reply too.
    constexpr uint32_t kFetchConnectMs = 5000;
    constexpr uint32_t kFetchDeadlineMs = 5000;
    constexpr uint32_t kDownloadConnectMs = 10000;
    constexpr uint32_t kDownloadStallMs = 10000;
    constexpr uint32_t kDownloadDeadlineMs = 120000;
    // Whatever the check hangs in, the game starts after this. Only a download, which shows a window, may take longer.
    constexpr DWORD kCheckHardWaitMs = 8000;
    // Fetch deadline + download deadline + margin so the game always starts.
    constexpr DWORD kWorkerHardWaitMs = kFetchDeadlineMs + kDownloadDeadlineMs + 10000;

    // Plain POD globals so DllMain runs with no CRT-heavy constructors.
    HMODULE g_self_module = nullptr;
    uint8_t* g_entry_addr = nullptr;
    uint8_t g_orig_bytes[kPatchSize]{};
    DWORD g_old_protect = 0;
    bool g_patched = false;

    using EntryFn = uint64_t(__fastcall*)(void*);

    bool IsBenchMode() noexcept {
        wchar_t buf[8]{};
        return GetEnvironmentVariableW(L"DR_BENCH_PORT", buf, 8) > 0;
    }

    const wchar_t* BaseNameW(const wchar_t* path) noexcept {
        const wchar_t* last = path;
        for (const wchar_t* p = path; *p; ++p) {
            if (*p == L'\\' || *p == L'/')
                last = p + 1;
        }
        return last;
    }

    bool IsTargetProcess() noexcept {
        wchar_t exe_path[MAX_PATH]{};
        const DWORD len = GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
        if (len == 0 || len >= MAX_PATH)
            return false;
        return CompareStringOrdinal(BaseNameW(exe_path), -1, kTargetExeName, -1, TRUE) == CSTR_EQUAL;
    }

    bool GetDirFromPath(const wchar_t* path, std::wstring& out_dir) noexcept {
        try {
            std::wstring full(path);
            const size_t sep = full.find_last_of(L"\\/");
            if (sep == std::wstring::npos)
                return false;
            out_dir = full.substr(0, sep);
            return true;
        } catch (...) {
            return false;
        }
    }

    std::wstring Utf8ToWide(const std::string& s) {
        if (s.empty())
            return {};
        const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                                               nullptr, 0);
        if (needed <= 0)
            return {};
        std::wstring out(static_cast<size_t>(needed), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                            out.data(), needed);
        return out;
    }

#ifdef DELTARING_TEST_UPDATE
    std::string WideToUtf8(const std::wstring& s) {
        if (s.empty())
            return {};
        const int needed = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                                               nullptr, 0, nullptr, nullptr);
        if (needed <= 0)
            return {};
        std::string out(static_cast<size_t>(needed), '\0');
        WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                            out.data(), needed, nullptr, nullptr);
        return out;
    }
#endif

    bool IsExecutableProtect(DWORD protect) noexcept {
        if (protect & (PAGE_GUARD | PAGE_NOACCESS))
            return false;
        const DWORD base = protect & 0xFF;
        return base == PAGE_EXECUTE ||
               base == PAGE_EXECUTE_READ ||
               base == PAGE_EXECUTE_READWRITE ||
               base == PAGE_EXECUTE_WRITECOPY;
    }

    uint8_t* GetExeEntryPoint() noexcept {
        auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
        if (!base)
            return nullptr;
        auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE)
            return nullptr;
        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE)
            return nullptr;
        if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
            return nullptr;
        if (nt->OptionalHeader.AddressOfEntryPoint == 0)
            return nullptr;
        return base + nt->OptionalHeader.AddressOfEntryPoint;
    }

    bool PatchEntryPoint(void* detour) noexcept {
        uint8_t* entry = GetExeEntryPoint();
        if (!entry)
            return false;

        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(entry, &mbi, sizeof(mbi)) == 0)
            return false;
        if (mbi.State != MEM_COMMIT || !IsExecutableProtect(mbi.Protect))
            return false;

        const auto region_end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (reinterpret_cast<uintptr_t>(entry) + kPatchSize > region_end)
            return false;

        DWORD old_protect = 0;
        if (!VirtualProtect(entry, kPatchSize, PAGE_EXECUTE_READWRITE, &old_protect))
            return false;

        // Leave page writable until EntryDetour restores the original bytes and protection.
        std::memcpy(g_orig_bytes, entry, kPatchSize);
        uint8_t jump[kPatchSize] = {
            0xFF, 0x25, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        };
        const uint64_t target = reinterpret_cast<uint64_t>(detour);
        std::memcpy(jump + 6, &target, sizeof(target));
        std::memcpy(entry, jump, kPatchSize);
        FlushInstructionCache(GetCurrentProcess(), entry, kPatchSize);

        g_entry_addr = entry;
        g_old_protect = old_protect;
        g_patched = true;
        return true;
    }

    bool RestoreEntryPoint() noexcept {
        if (!g_patched || !g_entry_addr)
            return false;
        std::memcpy(g_entry_addr, g_orig_bytes, kPatchSize);
        FlushInstructionCache(GetCurrentProcess(), g_entry_addr, kPatchSize);
        DWORD ignored = 0;
        const bool ok = VirtualProtect(g_entry_addr, kPatchSize, g_old_protect, &ignored) != FALSE;
        g_patched = false;
        return ok;
    }

    struct WorkerState {
        std::wstring dir;
        std::wstring loader_path;
        std::atomic<bool> too_late{false};
        std::atomic<bool> check_over{false}; // set once, by the worker before a download or by the main thread that gives up
        std::atomic<bool> cancel{false};
        bool suppress_ui = false;
    };

    DWORD WINAPI FallbackLoadThread(LPVOID) noexcept {
        wchar_t dll_path[MAX_PATH]{};
        const DWORD len = GetModuleFileNameW(g_self_module, dll_path, MAX_PATH);
        if (len == 0 || len >= MAX_PATH)
            return 0;
        std::wstring dir;
        if (!GetDirFromPath(dll_path, dir))
            return 0;
        const std::wstring mod_path = dir + L"\\DeltaRing.dll";
        LoadLibraryExW(mod_path.c_str(), nullptr, 0);
        return 0;
    }

    void CheckLoaderHash(const std::wstring& loader_path, const DeltaRing::Manifest& manifest) noexcept {
        uint8_t digest[DeltaRing::kSha256Size]{};
        uint64_t size = 0;
        if (!DeltaRing::Sha256File(loader_path, digest, &size)) {
            DeltaRing::Loader::LogLine("could not hash loader DLL");
            return;
        }
        if (size != manifest.loader.size ||
            std::memcmp(digest, manifest.loader.sha256, DeltaRing::kSha256Size) != 0) {
            DeltaRing::Loader::LogLine("loader differs from manifest; run Setup");
        }
    }

    DWORD WINAPI UpdateWorkerProc(LPVOID param) noexcept {
        std::unique_ptr<std::shared_ptr<WorkerState>> holder(
            static_cast<std::shared_ptr<WorkerState>*>(param));
        std::shared_ptr<WorkerState> state = std::move(*holder);
        holder.reset();

        try {
            if (!state)
                return 0;

            DeltaRing::UpdateLock update_lock(state->dir);
            if (!update_lock.acquired()) {
                DeltaRing::Loader::LogLine("update lock busy; skipping update check");
                return 0;
            }

#ifdef DELTARING_TEST_UPDATE
            if (GetEnvironmentVariableW(L"DELTARING_TEST_STUCK", nullptr, 0) > 0)
                Sleep(20000);
#endif
            DeltaRing::HttpOptions fetch_opts{};
            fetch_opts.connect_timeout_ms = kFetchConnectMs;
            fetch_opts.receive_timeout_ms = kFetchDeadlineMs;
            fetch_opts.deadline_ms = kFetchDeadlineMs;
            fetch_opts.cancel = &state->cancel;

            const DeltaRing::FetchResult fetch = DeltaRing::FetchLatest(fetch_opts);
            if (!fetch.ok) {
                DeltaRing::Loader::LogFmt("fetch failed (%d): %s",
                                          static_cast<int>(fetch.status), fetch.error.c_str());
                return 0;
            }

            const std::string ver_str = DeltaRing::FormatVersion(fetch.manifest.version);
            DeltaRing::Loader::LogFmt("manifest fetched: version %s", ver_str.c_str());

            CheckLoaderHash(state->loader_path, fetch.manifest);

            std::optional<DeltaRing::Version> floor;
            const DeltaRing::UpdateDecision decision =
                DeltaRing::CompareWithInstalled(state->dir, fetch.manifest, &floor);

            switch (decision) {
            case DeltaRing::UpdateDecision::UpToDate:
                DeltaRing::KeepManifest(state->dir, fetch.manifest);
                DeltaRing::Loader::LogLine("mod is up to date");
                return 0;
            case DeltaRing::UpdateDecision::LocalNewer:
                DeltaRing::Loader::LogFmt("local version %s is newer than %s; leaving alone",
                                          floor ? DeltaRing::FormatVersion(*floor).c_str() : "?",
                                          ver_str.c_str());
                return 0;
            case DeltaRing::UpdateDecision::Update:
                DeltaRing::Loader::LogFmt("updating mod to %s", ver_str.c_str());
                break;
            case DeltaRing::UpdateDecision::Repair:
                DeltaRing::Loader::LogFmt("repairing mod %s", ver_str.c_str());
                break;
            }

            if (state->check_over.exchange(true, std::memory_order_acq_rel))
                return 0; // too late, the game has started

            DeltaRing::Loader::ProgressWindow window;
            if (!state->suppress_ui) {
                std::shared_ptr<std::atomic<bool>> cancel_flag(state, &state->cancel);
                window.Open(Utf8ToWide(ver_str), cancel_flag);
            }

            DeltaRing::HttpOptions dl_opts{};
            dl_opts.connect_timeout_ms = kDownloadConnectMs;
            dl_opts.receive_timeout_ms = kDownloadStallMs;
            dl_opts.deadline_ms = kDownloadDeadlineMs;
            dl_opts.cancel = &state->cancel;
            dl_opts.progress = [&window](uint64_t received, uint64_t total) {
                window.SetProgress(received, total);
            };

            const DeltaRing::DownloadResult dl =
                DeltaRing::Download(fetch.manifest, fetch.manifest.mod, dl_opts);
            if (!dl.ok) {
                window.Close();
                if (state->cancel.load(std::memory_order_acquire))
                    DeltaRing::Loader::LogLine("update skipped by user");
                else
                    DeltaRing::Loader::LogFmt("download failed: %s", dl.error.c_str());
                return 0;
            }

            if (state->too_late.load(std::memory_order_acquire)) {
                window.Close();
                DeltaRing::Loader::LogLine("abandoned worker skipped ApplyMod after timeout");
                return 0;
            }

            if (state->cancel.load(std::memory_order_acquire)) {
                window.Close();
                DeltaRing::Loader::LogLine("update skipped before swap");
                return 0;
            }

            const DeltaRing::ApplyResult apply =
                DeltaRing::ApplyMod(state->dir, dl.bytes, fetch.manifest);
            window.Close();

            if (!apply.ok) {
                DeltaRing::Loader::LogFmt("apply failed (%d): %s",
                                          static_cast<int>(apply.status), apply.error.c_str());
                return 0;
            }
            DeltaRing::Loader::LogFmt("applied mod %s", ver_str.c_str());
        } catch (...) {
            DeltaRing::Loader::LogLine("unexpected exception in update worker");
        }
        return 0;
    }

    void Start() noexcept {
        try {
            wchar_t dll_path[MAX_PATH]{};
            const DWORD len = GetModuleFileNameW(g_self_module, dll_path, MAX_PATH);
            if (len == 0 || len >= MAX_PATH)
                return;

            std::wstring dir;
            if (!GetDirFromPath(dll_path, dir))
                return;

            DeltaRing::Loader::LogInit(dir);
            DeltaRing::Loader::LogLine("DeltaRing loader starting");

#ifdef DELTARING_TEST_UPDATE
            wchar_t test_url[512]{};
            const DWORD url_len = GetEnvironmentVariableW(L"DELTARING_TEST_URL", test_url, 512);
            if (url_len > 0 && url_len < 512) {
                const std::string utf8_url = WideToUtf8(std::wstring(test_url, url_len));
                if (DeltaRing::SetTestBaseUrl(utf8_url)) {
                    DeltaRing::Loader::LogFmt("using test base url: %s", utf8_url.c_str());
                } else {
                    DeltaRing::Loader::LogFmt("rejected invalid DELTARING_TEST_URL: %s",
                                              utf8_url.c_str());
                }
            }
#endif

            const bool suppress_ui = IsBenchMode();

            std::string recover_err;
            if (!DeltaRing::Recover(dir, &recover_err)) {
                DeltaRing::Loader::LogFmt("Recover failed: %s", recover_err.c_str());
            }

            auto state = std::make_shared<WorkerState>();
            state->dir = dir;
            state->loader_path = dll_path;
            state->suppress_ui = suppress_ui;

            auto* param = new (std::nothrow) std::shared_ptr<WorkerState>(state);
            if (param) {
                HANDLE thread = CreateThread(nullptr, 0, UpdateWorkerProc, param, 0, nullptr);
                if (!thread) {
                    delete param;
                    DeltaRing::Loader::LogLine("failed to create update worker thread");
                } else {
                    // Do not pump messages on the game's main thread.
                    DWORD wait = WaitForSingleObject(thread, kCheckHardWaitMs);
                    if (wait == WAIT_TIMEOUT && state->check_over.exchange(true, std::memory_order_acq_rel))
                        wait = WaitForSingleObject(thread, kWorkerHardWaitMs); // it downloads
                    if (wait == WAIT_TIMEOUT) {
                        state->too_late.store(true, std::memory_order_release);
                        state->cancel.store(true, std::memory_order_release);
                        DeltaRing::Loader::LogLine("update worker hit hard limit; starting game");
                    }
                    CloseHandle(thread);
                }
            }

            const std::wstring mod_path = dir + L"\\DeltaRing.dll";
            bool loaded = false;
            std::wstring reason;
            {
                DeltaRing::FilesLock files_lock(dir, 5000);
                if (!files_lock.acquired()) {
                    DeltaRing::Loader::LogLine("files lock timeout before LoadLibrary");
                }

                const DWORD attrs = GetFileAttributesW(mod_path.c_str());
                if (attrs == INVALID_FILE_ATTRIBUTES) {
                    reason = L"DeltaRing.dll is missing.";
                    DeltaRing::Loader::LogLine("DeltaRing.dll is missing");
                } else {
                    HMODULE mod = LoadLibraryExW(mod_path.c_str(), nullptr, 0);
                    if (mod) {
                        loaded = true;
                        DeltaRing::Loader::LogLine("loaded DeltaRing.dll");
                    } else {
                        const DWORD gle = GetLastError();
                        wchar_t buf[128]{};
                        std::swprintf(buf, 128, L"DeltaRing.dll failed to load (error %lu).", gle);
                        reason = buf;
                        DeltaRing::Loader::LogFmt("failed to load DeltaRing.dll (error %lu)", gle);
                    }
                }
            }

            if (!loaded && !suppress_ui) {
                DeltaRing::Loader::ShowMissingModNotice(reason);
            }
        } catch (...) {
            DeltaRing::Loader::LogLine("unexpected exception in Start");
        }
    }

    uint64_t __fastcall EntryDetour(void* arg) noexcept {
        if (!RestoreEntryPoint()) {
            if (!IsBenchMode()) {
                MessageBoxW(nullptr,
                            L"DeltaRing loader could not restore the game entry point.",
                            L"DeltaRing", MB_OK | MB_ICONERROR);
            }
            TerminateProcess(GetCurrentProcess(), 1);
            return 1;
        }
        Start();
        return reinterpret_cast<EntryFn>(g_entry_addr)(arg);
    }
}

BOOL APIENTRY DllMain(HINSTANCE hinst, DWORD reason, LPVOID) noexcept {
    if (reason != DLL_PROCESS_ATTACH)
        return TRUE;

    DisableThreadLibraryCalls(hinst);
    g_self_module = hinst;

    if (!IsTargetProcess())
        return TRUE;

    if (!PatchEntryPoint(reinterpret_cast<void*>(&EntryDetour))) {
        if (!IsBenchMode()) {
            HANDLE t = CreateThread(nullptr, 0, FallbackLoadThread, nullptr, 0, nullptr);
            if (t)
                CloseHandle(t);
        }
    }
    return TRUE;
}
