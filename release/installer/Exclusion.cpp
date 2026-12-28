#include "installer/Exclusion.h"
#include "installer/Game.h"

#include "common/Update.h"

#include <Windows.h>
#include <CommCtrl.h>
#include <shellapi.h>
#include <wincrypt.h>

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace DeltaRing::Setup {
    namespace {
        bool EqualsIgnoreCase(std::wstring_view a, std::wstring_view b) noexcept {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i) {
                if (std::towlower(a[i]) != std::towlower(b[i]))
                    return false;
            }
            return true;
        }

        bool EndsWithIgnoreCase(std::wstring_view s, std::wstring_view suffix) noexcept {
            if (s.size() < suffix.size())
                return false;
            return EqualsIgnoreCase(s.substr(s.size() - suffix.size()), suffix);
        }

        bool IsReparsePoint(const std::wstring& path) noexcept {
            const DWORD attrs = GetFileAttributesW(path.c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES)
                return false;
            return (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        }

        bool HasReparsePointInChain(const std::wstring& full_path) noexcept {
            // Expect drive path like C:\...
            if (full_path.size() < 3 || full_path[1] != L':' || full_path[2] != L'\\')
                return true;

            std::wstring cur = full_path.substr(0, 3);
            size_t pos = 3;
            while (pos < full_path.size()) {
                size_t next = full_path.find(L'\\', pos);
                if (next == std::wstring::npos)
                    next = full_path.size();
                if (next > pos) {
                    if (cur.back() != L'\\')
                        cur.push_back(L'\\');
                    cur += full_path.substr(pos, next - pos);
                    const DWORD attrs = GetFileAttributesW(cur.c_str());
                    if (attrs == INVALID_FILE_ATTRIBUTES)
                        return true;
                    if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
                        return true;
                }
                pos = next + 1;
            }
            return false;
        }

        std::wstring GetSystemPowerShellPath() {
            wchar_t sysdir[MAX_PATH]{};
            const UINT len = GetSystemDirectoryW(sysdir, MAX_PATH);
            if (len == 0 || len >= MAX_PATH)
                return {};
            return JoinPath(std::wstring(sysdir, len), L"WindowsPowerShell\\v1.0\\powershell.exe");
        }

        std::wstring ReadMultiSz(HKEY hkey, const wchar_t* name, std::vector<std::wstring>& out) {
            out.clear();
            DWORD type = 0;
            DWORD size = 0;
            if (RegQueryValueExW(hkey, name, nullptr, &type, nullptr, &size) != ERROR_SUCCESS)
                return {};
            if (type != REG_MULTI_SZ || size < sizeof(wchar_t))
                return {};

            std::wstring buf(size / sizeof(wchar_t), L'\0');
            if (RegQueryValueExW(hkey, name, nullptr, &type,
                                 reinterpret_cast<LPBYTE>(buf.data()), &size) != ERROR_SUCCESS)
                return {};

            size_t i = 0;
            while (i < buf.size() && buf[i] != L'\0') {
                size_t end = buf.find(L'\0', i);
                if (end == std::wstring::npos)
                    end = buf.size();
                if (end > i)
                    out.push_back(buf.substr(i, end - i));
                i = end + 1;
            }
            return {};
        }

        bool WriteMultiSz(HKEY hkey, const wchar_t* name, const std::vector<std::wstring>& values) {
            if (values.empty()) {
                const LONG del = RegDeleteValueW(hkey, name);
                return del == ERROR_SUCCESS || del == ERROR_FILE_NOT_FOUND;
            }
            std::wstring blob;
            for (const auto& v : values) {
                blob += v;
                blob.push_back(L'\0');
            }
            blob.push_back(L'\0');
            const DWORD bytes = static_cast<DWORD>(blob.size() * sizeof(wchar_t));
            return RegSetValueExW(hkey, name, 0, REG_MULTI_SZ,
                                  reinterpret_cast<const BYTE*>(blob.data()), bytes) == ERROR_SUCCESS;
        }

        std::vector<std::wstring> LoadRecordedPaths() noexcept {
            std::vector<std::wstring> out;
            HKEY hkey = nullptr;
            if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kExclusionRegSubkey, 0, KEY_READ, &hkey) != ERROR_SUCCESS)
                return out;
            ReadMultiSz(hkey, L"Exclusions", out);
            RegCloseKey(hkey);
            return out;
        }

        bool SaveRecordedPaths(const std::vector<std::wstring>& paths) noexcept {
            HKEY hkey = nullptr;
            if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, kExclusionRegSubkey, 0, nullptr, 0,
                                KEY_SET_VALUE | KEY_READ, nullptr, &hkey, nullptr) != ERROR_SUCCESS) {
                return false;
            }
            const bool ok = WriteMultiSz(hkey, L"Exclusions", paths);
            RegCloseKey(hkey);
            return ok;
        }

        bool RunPowerShellScript(const std::wstring& script, std::string& out_stdout,
                                 DWORD& out_exit_code) noexcept {
            out_stdout.clear();
            out_exit_code = 0;

            const std::wstring ps_exe = GetSystemPowerShellPath();
            if (ps_exe.empty())
                return false;

            const std::wstring encoded = EncodePowerShellCommand(script);
            if (encoded.empty())
                return false;

            std::wstring cmd = L"\"" + ps_exe + L"\" -NoProfile -NonInteractive -EncodedCommand " + encoded;

            SECURITY_ATTRIBUTES sa{};
            sa.nLength = sizeof(sa);
            sa.bInheritHandle = TRUE;

            HANDLE read_pipe = nullptr;
            HANDLE write_pipe = nullptr;
            if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0))
                return false;
            SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

            STARTUPINFOW si{};
            si.cb = sizeof(si);
            si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
            si.wShowWindow = SW_HIDE;
            si.hStdOutput = write_pipe;
            si.hStdError = write_pipe;

            PROCESS_INFORMATION pi{};
            std::vector<wchar_t> cmd_buf(cmd.begin(), cmd.end());
            cmd_buf.push_back(L'\0');

            const BOOL ok = CreateProcessW(ps_exe.c_str(), cmd_buf.data(), nullptr, nullptr, TRUE,
                                           CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
            CloseHandle(write_pipe);
            if (!ok) {
                CloseHandle(read_pipe);
                return false;
            }

            constexpr uint64_t kPowerShellTimeoutMs = 60000;
            constexpr size_t kMaxOutputBytes = 256 * 1024;
            const uint64_t deadline = GetTickCount64() + kPowerShellTimeoutMs;
            bool timed_out = false;
            bool pipe_open = true;
            char buf[4096];

            auto drain_pipe = [&]() noexcept {
                while (pipe_open) {
                    DWORD avail = 0;
                    if (!PeekNamedPipe(read_pipe, nullptr, 0, nullptr, &avail, nullptr)) {
                        pipe_open = false;
                        break;
                    }
                    if (avail == 0)
                        break;
                    const DWORD to_read = (avail < sizeof(buf)) ? avail : static_cast<DWORD>(sizeof(buf));
                    DWORD read = 0;
                    if (!ReadFile(read_pipe, buf, to_read, &read, nullptr) || read == 0) {
                        pipe_open = false;
                        break;
                    }
                    if (out_stdout.size() < kMaxOutputBytes) {
                        const size_t keep = (std::min)(static_cast<size_t>(read),
                                                       kMaxOutputBytes - out_stdout.size());
                        try {
                            out_stdout.append(buf, keep);
                        } catch (...) {
                        }
                    }
                }
            };

            for (;;) {
                drain_pipe();

                const uint64_t now = GetTickCount64();
                if (now >= deadline) {
                    timed_out = true;
                    break;
                }

                const uint64_t rem = deadline - now;
                const DWORD slice = static_cast<DWORD>(rem < 25 ? rem : 25);
                const DWORD w = WaitForSingleObject(pi.hProcess, slice);
                if (w == WAIT_OBJECT_0) {
                    drain_pipe();
                    break;
                }
            }

            if (timed_out) {
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 5000);
            } else {
                GetExitCodeProcess(pi.hProcess, &out_exit_code);
            }

            CloseHandle(read_pipe);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            return !timed_out;
        }

        // The script answers with positions in its list, because a console mangles letters outside its code page.
        std::vector<std::wstring> PathsAdded(const std::string& text, const std::vector<std::wstring>& paths) {
            std::vector<std::wstring> out;
            std::istringstream lines(text);
            std::string line;
            while (std::getline(lines, line)) {
                for (size_t i = 0; i < paths.size(); ++i) {
                    const std::string added = "ADDED:" + std::to_string(i);
                    if (line == added || line == added + "\r")
                        out.push_back(paths[i]);
                }
            }
            return out;
        }

        void AddUniquePath(std::vector<std::wstring>& list, const std::wstring& path) {
            for (const auto& existing : list) {
                if (EqualsIgnoreCase(existing, path))
                    return;
            }
            list.push_back(path);
        }

        void RemoveMatchingPaths(std::vector<std::wstring>& list,
                                 const std::vector<std::wstring>& to_remove) {
            list.erase(std::remove_if(list.begin(), list.end(), [&](const std::wstring& item) {
                           for (const auto& r : to_remove) {
                               if (EqualsIgnoreCase(item, r))
                                   return true;
                           }
                           return false;
                       }),
                       list.end());
        }

        ExclusionOfferResult LaunchElevatedHelper(HWND parent, bool add,
                                                  const std::wstring& win64_dir) noexcept {
            ExclusionOfferResult result{};
            wchar_t exe_path[MAX_PATH]{};
            const DWORD len = GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
            if (len == 0 || len >= MAX_PATH) {
                result.outcome = ExclusionOfferOutcome::Failed;
                result.exit_code = static_cast<int>(ExclusionExitCode::PowerShellLaunchFailed);
                result.message = L"Couldn't find the installer executable path.";
                return result;
            }

            const std::wstring flag = add ? L"--exclude" : L"--unexclude";
            const std::wstring params = flag + L" \"" + win64_dir + L"\"";

            SHELLEXECUTEINFOW sei{};
            sei.cbSize = sizeof(sei);
            sei.fMask = SEE_MASK_NOCLOSEPROCESS;
            sei.hwnd = parent;
            sei.lpVerb = L"runas";
            sei.lpFile = exe_path;
            sei.lpParameters = params.c_str();
            sei.nShow = SW_HIDE;

            if (!ShellExecuteExW(&sei)) {
                const DWORD err = GetLastError();
                if (err == ERROR_CANCELLED) {
                    result.outcome = ExclusionOfferOutcome::Cancelled;
                    result.exit_code = static_cast<int>(ExclusionExitCode::Cancelled);
                    result.message = L"Administrator prompt was cancelled. Continuing without changing exclusions.";
                } else {
                    result.outcome = ExclusionOfferOutcome::Failed;
                    result.exit_code = static_cast<int>(ExclusionExitCode::PowerShellLaunchFailed);
                    result.message = L"Couldn't start the Windows Security exclusion helper.";
                }
                return result;
            }

            DWORD exit_code = 0;
            if (sei.hProcess) {
                const DWORD wait = WaitForSingleObject(sei.hProcess, 120000);
                if (wait == WAIT_TIMEOUT) {
                    CloseHandle(sei.hProcess);
                    result.outcome = ExclusionOfferOutcome::Failed;
                    result.exit_code = static_cast<int>(ExclusionExitCode::PowerShellFailed);
                    result.message = L"The Windows Security exclusion helper didn't answer in time.";
                    return result;
                }
                GetExitCodeProcess(sei.hProcess, &exit_code);
                CloseHandle(sei.hProcess);
            }

            result.exit_code = static_cast<int>(exit_code);
            if (exit_code == 0) {
                result.outcome = add ? ExclusionOfferOutcome::Added : ExclusionOfferOutcome::Removed;
                result.message = add
                    ? L"Windows Security exclusions added."
                    : L"Windows Security exclusions removed.";
            } else {
                result.outcome = ExclusionOfferOutcome::Failed;
                result.message = add
                    ? L"Couldn't add Windows Security exclusions (code " + std::to_wstring(exit_code) + L")."
                    : L"Couldn't remove Windows Security exclusions (code " + std::to_wstring(exit_code) + L").";
            }
            return result;
        }

#ifdef DELTARING_TEST_UPDATE
        std::wstring ReadEnvVar(const wchar_t* name) {
            wchar_t buf[1024]{};
            const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
            if (n == 0 || n >= std::size(buf))
                return {};
            return std::wstring(buf, n);
        }

        ExclusionOfferResult TestExclusionBackend(bool add, const std::wstring& win64_dir) noexcept {
            ExclusionOfferResult result{};
            const std::wstring answer = ReadEnvVar(L"DELTARING_TEST_EXCLUSION");
            const bool accept = EqualsIgnoreCase(answer, L"yes") || EqualsIgnoreCase(answer, L"1");
            if (!accept) {
                result.outcome = ExclusionOfferOutcome::Declined;
                result.message = L"Skipped Windows Security exclusion.";
                return result;
            }

            const auto targets = GetExclusionTargetPaths(win64_dir);
            std::wstring script;
            std::string err;
            if (!BuildExclusionScript(add, targets, script, &err)) {
                result.outcome = ExclusionOfferOutcome::Failed;
                result.exit_code = static_cast<int>(ExclusionExitCode::InvalidScriptInput);
                result.message = L"Failed to build exclusion script.";
                return result;
            }

            const std::wstring log_path = ReadEnvVar(L"DELTARING_TEST_EXCLUSION_LOG");
            if (!log_path.empty()) {
                HANDLE h = CreateFileW(log_path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
                                       nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (h != INVALID_HANDLE_VALUE) {
                    const int bytes = WideCharToMultiByte(CP_UTF8, 0, script.data(),
                                                          static_cast<int>(script.size()),
                                                          nullptr, 0, nullptr, nullptr);
                    if (bytes > 0) {
                        std::string utf8(static_cast<size_t>(bytes), '\0');
                        WideCharToMultiByte(CP_UTF8, 0, script.data(),
                                            static_cast<int>(script.size()),
                                            utf8.data(), bytes, nullptr, nullptr);
                        utf8 += "\n---\n";
                        DWORD written = 0;
                        WriteFile(h, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
                    }
                    CloseHandle(h);
                }
            }

            result.outcome = add ? ExclusionOfferOutcome::Added : ExclusionOfferOutcome::Removed;
            result.message = add ? L"Test exclusion script written." : L"Test unexclusion script written.";
            return result;
        }
#endif
    }

    bool ParseExclusionCommandLine(int argc, wchar_t* const* argv, bool& out_add,
                                   std::wstring& out_dir) noexcept {
        out_add = false;
        out_dir.clear();
        if (argc != 3 || !argv || !argv[1] || !argv[2])
            return false;
        const std::wstring_view flag = argv[1];
        if (flag == L"--exclude") {
            out_add = true;
        } else if (flag == L"--unexclude") {
            out_add = false;
        } else {
            return false;
        }
        if (argv[2][0] == L'\0')
            return false;
        try {
            out_dir = argv[2];
            return true;
        } catch (...) {
            return false;
        }
    }

    bool IsSafeExclusionPath(const std::wstring& path, std::string* out_error) noexcept {
        auto fail = [&](const char* msg) {
            if (out_error) {
                try {
                    *out_error = msg;
                } catch (...) {
                }
            }
            return false;
        };

        if (path.empty())
            return fail("empty path");
        if (path.size() > kMaxExclusionPathLen)
            return fail("path exceeds 240 characters");

        for (wchar_t ch : path) {
            if (ch < 0x20 || ch == 0x7F)
                return fail("path contains control character");
            if (ch == L'*' || ch == L'?' || ch == L'[' || ch == L']')
                return fail("path contains wildcard character");
        }
        return true;
    }

    bool BuildExclusionScript(bool add, const std::vector<std::wstring>& paths,
                              std::wstring& out_script, std::string* out_error) {
        out_script.clear();
        if (paths.empty()) {
            if (out_error)
                *out_error = "no paths provided";
            return false;
        }

        for (const auto& p : paths) {
            if (!IsSafeExclusionPath(p, out_error))
                return false;
        }

        std::wostringstream ss;
        ss << L"$ErrorActionPreference = 'Stop'\n";
        // This runs as administrator: only Windows' own modules, none from the user's folders.
        ss << L"$env:PSModulePath = \"$PSHOME\\Modules\"\n";
        ss << L"$targets = @(\n";
        for (size_t i = 0; i < paths.size(); ++i) {
            const std::wstring b64 = EncodePowerShellCommand(paths[i]);
            if (b64.empty()) {
                if (out_error)
                    *out_error = "failed to encode path";
                return false;
            }
            ss << L"  [Text.Encoding]::Unicode.GetString([Convert]::FromBase64String('"
               << b64 << L"'))";
            if (i + 1 < paths.size())
                ss << L",";
            ss << L"\n";
        }
        ss << L")\n";
        ss << L"$existing = @((Get-MpPreference).ExclusionPath | Where-Object { $_ })\n";

        if (add) {
            ss << L"$toAdd = @()\n";
            ss << L"foreach ($t in $targets) {\n";
            ss << L"  if (-not ($existing | Where-Object { $_.Equals($t, [System.StringComparison]::OrdinalIgnoreCase) })) {\n";
            ss << L"    $toAdd += $t\n";
            ss << L"  }\n";
            ss << L"}\n";
            ss << L"if ($toAdd.Count -gt 0) {\n";
            ss << L"  Add-MpPreference -ExclusionPath $toAdd\n";
            ss << L"  foreach ($a in $toAdd) { Write-Output ('ADDED:' + [Array]::IndexOf($targets, $a)) }\n";
            ss << L"}\n";
            ss << L"$after = @((Get-MpPreference).ExclusionPath | Where-Object { $_ })\n";
            ss << L"foreach ($t in $targets) {\n";
            ss << L"  if (-not ($after | Where-Object { $_.Equals($t, [System.StringComparison]::OrdinalIgnoreCase) })) {\n";
            ss << L"    exit 7\n";
            ss << L"  }\n";
            ss << L"}\n";
        } else {
            ss << L"$toRemove = @()\n";
            ss << L"foreach ($t in $targets) {\n";
            ss << L"  if ($existing | Where-Object { $_.Equals($t, [System.StringComparison]::OrdinalIgnoreCase) }) {\n";
            ss << L"    $toRemove += $t\n";
            ss << L"  }\n";
            ss << L"}\n";
            ss << L"if ($toRemove.Count -gt 0) {\n";
            ss << L"  Remove-MpPreference -ExclusionPath $toRemove\n";
            ss << L"  foreach ($r in $toRemove) { Write-Output ('REMOVED:' + [Array]::IndexOf($targets, $r)) }\n";
            ss << L"}\n";
            ss << L"$after = @((Get-MpPreference).ExclusionPath | Where-Object { $_ })\n";
            ss << L"foreach ($t in $targets) {\n";
            ss << L"  if ($after | Where-Object { $_.Equals($t, [System.StringComparison]::OrdinalIgnoreCase) }) {\n";
            ss << L"    exit 7\n";
            ss << L"  }\n";
            ss << L"}\n";
        }
        ss << L"exit 0\n";

        out_script = ss.str();
        return true;
    }

    std::wstring EncodePowerShellCommand(const std::wstring& script) {
        if (script.empty())
            return {};
        const auto* bytes = reinterpret_cast<const BYTE*>(script.data());
        const DWORD byte_len = static_cast<DWORD>(script.size() * sizeof(wchar_t));
        DWORD out_chars = 0;
        if (!CryptBinaryToStringW(bytes, byte_len, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
                                  nullptr, &out_chars)) {
            return {};
        }
        std::wstring out(out_chars, L'\0');
        if (!CryptBinaryToStringW(bytes, byte_len, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
                                  out.data(), &out_chars)) {
            return {};
        }
        while (!out.empty() && out.back() == L'\0')
            out.pop_back();
        return out;
    }

    std::vector<std::wstring> GetExclusionTargetPaths(const std::wstring& win64_dir) {
        return {
            JoinPath(win64_dir, kLoaderFileName),
            JoinPath(win64_dir, kModFileName),
        };
    }

    bool ValidateExclusionDir(const std::wstring& dir, std::wstring& out_canonical,
                              std::string* out_error) noexcept {
        out_canonical.clear();
        auto fail = [&](const char* msg) {
            if (out_error) {
                try {
                    *out_error = msg;
                } catch (...) {
                }
            }
            return false;
        };

        if (!IsSafeExclusionPath(dir, out_error))
            return false;

        try {
            const std::wstring canon = CanonicalizePath(dir);
            if (!IsSafeExclusionPath(canon, out_error))
                return false;

            // Reject UNC paths and require a local fixed drive.
            if (canon.size() < 4 || canon[0] == L'\\' || canon[1] != L':' || canon[2] != L'\\')
                return fail("path must be on a local fixed drive");

            const std::wstring root = canon.substr(0, 3);
            if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED)
                return fail("path must be on a fixed local drive");

            if (!EndsWithIgnoreCase(canon, L"\\MCC\\Binaries\\Win64"))
                return fail("folder must be MCC\\Binaries\\Win64");

            const DWORD attrs = GetFileAttributesW(canon.c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0)
                return fail("directory does not exist");

            if (HasReparsePointInChain(canon))
                return fail("path contains a reparse point or symbolic link");

            const std::wstring exe_path = JoinPath(canon, kMccExeName);
            const DWORD exe_attrs = GetFileAttributesW(exe_path.c_str());
            if (exe_attrs == INVALID_FILE_ATTRIBUTES || (exe_attrs & FILE_ATTRIBUTE_DIRECTORY) != 0)
                return fail("MCC-Win64-Shipping.exe not found in folder");
            if (IsReparsePoint(exe_path))
                return fail("MCC-Win64-Shipping.exe is a reparse point");

            for (const auto& target : GetExclusionTargetPaths(canon)) {
                if (!IsSafeExclusionPath(target, out_error))
                    return false;
            }

            out_canonical = canon;
            return true;
        } catch (...) {
            return fail("unexpected error validating path");
        }
    }

    bool HasRecordedExclusions(const std::wstring& win64_dir) noexcept {
        const auto recorded = LoadRecordedPaths();
        if (recorded.empty())
            return false;
        if (win64_dir.empty())
            return true;

        const auto targets = GetExclusionTargetPaths(CanonicalizePath(win64_dir));
        for (const auto& r : recorded) {
            for (const auto& t : targets) {
                if (EqualsIgnoreCase(r, t))
                    return true;
            }
        }
        return false;
    }

    int RunElevatedExclusionWorker(bool add, const std::wstring& dir) noexcept {
        std::wstring canon;
        if (!ValidateExclusionDir(dir, canon))
            return static_cast<int>(ExclusionExitCode::InvalidPath);

        const auto targets = GetExclusionTargetPaths(canon);
        std::vector<std::wstring> script_paths = targets;
        if (!add) {
            // Only remove paths that we actually recorded as added by us.
            const auto recorded = LoadRecordedPaths();
            script_paths.clear();
            for (const auto& t : targets) {
                for (const auto& r : recorded) {
                    if (EqualsIgnoreCase(t, r)) {
                        script_paths.push_back(t);
                        break;
                    }
                }
            }
            if (script_paths.empty())
                return static_cast<int>(ExclusionExitCode::Ok);
        }

        std::wstring script;
        if (!BuildExclusionScript(add, script_paths, script))
            return static_cast<int>(ExclusionExitCode::InvalidScriptInput);

        std::string output;
        DWORD exit_code = 0;
        if (!RunPowerShellScript(script, output, exit_code))
            return static_cast<int>(ExclusionExitCode::PowerShellLaunchFailed);

        if (exit_code == static_cast<DWORD>(ExclusionExitCode::VerifyFailed))
            return static_cast<int>(ExclusionExitCode::VerifyFailed);
        if (exit_code != 0)
            return static_cast<int>(ExclusionExitCode::PowerShellFailed);

        auto recorded = LoadRecordedPaths();
        std::vector<std::wstring> added_paths;
        if (add) {
            added_paths = PathsAdded(output, script_paths);
            for (const auto& p : added_paths)
                AddUniquePath(recorded, p);
        } else {
            RemoveMatchingPaths(recorded, script_paths);
        }
        if (!SaveRecordedPaths(recorded)) {
            if (add && !added_paths.empty()) {
                std::wstring rollback_script;
                if (BuildExclusionScript(false, added_paths, rollback_script)) {
                    std::string rollback_out;
                    DWORD rollback_exit = 0;
                    RunPowerShellScript(rollback_script, rollback_out, rollback_exit);
                }
            }
            return static_cast<int>(ExclusionExitCode::RegistryError);
        }

        return static_cast<int>(ExclusionExitCode::Ok);
    }

    ExclusionOfferResult OfferAddExclusion(HWND parent, const std::wstring& win64_dir) noexcept {
#ifdef DELTARING_TEST_UPDATE
        (void)parent;
        return TestExclusionBackend(true, win64_dir);
#else
        ExclusionOfferResult result{};
        const auto targets = GetExclusionTargetPaths(win64_dir);
        if (targets.size() != 2) {
            result.outcome = ExclusionOfferOutcome::Failed;
            return result;
        }

        std::wstring body =
            L"Windows Security sometimes flags and removes DeltaRing files.\n\n"
            L"If you add an exclusion, only these two exact files will be excluded "
            L"(downloads stay scanned):\n"
            L"  \u2022 " + targets[0] + L"\n"
            L"  \u2022 " + targets[1] + L"\n\n"
            L"Windows Security will no longer scan those two files. Because Steam's folder is writable, "
            L"programs running under your account could replace files there. "
            L"Adding an exclusion will ask Windows for administrator rights.";

        constexpr int kBtnAdd = 1001;
        constexpr int kBtnNoThanks = 1002;
        TASKDIALOG_BUTTON buttons[2]{};
        buttons[0].nButtonID = kBtnAdd;
        buttons[0].pszButtonText = L"Add exclusion\nAsk Windows for administrator rights to exclude these two files";
        buttons[1].nButtonID = kBtnNoThanks;
        buttons[1].pszButtonText = L"No thanks\nContinue without changing Windows Security settings";

        TASKDIALOGCONFIG cfg{};
        cfg.cbSize = sizeof(cfg);
        cfg.hwndParent = parent;
        cfg.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION;
        cfg.pszWindowTitle = L"Windows Security Exclusion";
        cfg.pszMainIcon = TD_SHIELD_ICON;
        cfg.pszMainInstruction = L"Add a Windows Security exclusion for DeltaRing?";
        cfg.pszContent = body.c_str();
        cfg.pButtons = buttons;
        cfg.cButtons = 2;
        cfg.nDefaultButton = kBtnNoThanks;

        int clicked = kBtnNoThanks;
        if (FAILED(TaskDialogIndirect(&cfg, &clicked, nullptr, nullptr)) || clicked != kBtnAdd) {
            result.outcome = ExclusionOfferOutcome::Declined;
            result.message = L"Continuing without adding Windows Security exclusions.";
            return result;
        }

        return LaunchElevatedHelper(parent, true, win64_dir);
#endif
    }

    ExclusionOfferResult OfferRemoveExclusion(HWND parent, const std::wstring& win64_dir) noexcept {
#ifdef DELTARING_TEST_UPDATE
        (void)parent;
        return TestExclusionBackend(false, win64_dir);
#else
        ExclusionOfferResult result{};
        if (!HasRecordedExclusions(win64_dir)) {
            result.outcome = ExclusionOfferOutcome::Declined;
            return result;
        }

        constexpr int kBtnRemove = 2001;
        constexpr int kBtnKeep = 2002;
        TASKDIALOG_BUTTON buttons[2]{};
        buttons[0].nButtonID = kBtnRemove;
        buttons[0].pszButtonText = L"Remove exclusion\nAsk Windows for administrator rights to remove the exclusions we added";
        buttons[1].nButtonID = kBtnKeep;
        buttons[1].pszButtonText = L"Keep exclusion\nLeave Windows Security settings as they are";

        TASKDIALOGCONFIG cfg{};
        cfg.cbSize = sizeof(cfg);
        cfg.hwndParent = parent;
        cfg.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION;
        cfg.pszWindowTitle = L"Windows Security Exclusion";
        cfg.pszMainIcon = TD_SHIELD_ICON;
        cfg.pszMainInstruction = L"Remove the Windows Security exclusion added by DeltaRing?";
        cfg.pszContent = L"Only exclusions that DeltaRing Setup added will be removed.";
        cfg.pButtons = buttons;
        cfg.cButtons = 2;
        cfg.nDefaultButton = kBtnKeep;

        int clicked = kBtnKeep;
        if (FAILED(TaskDialogIndirect(&cfg, &clicked, nullptr, nullptr)) || clicked != kBtnRemove) {
            result.outcome = ExclusionOfferOutcome::Declined;
            return result;
        }

        return LaunchElevatedHelper(parent, false, win64_dir);
#endif
    }
}
