#pragma once

#include <Windows.h>

#include <cstddef>
#include <string>
#include <vector>

namespace DeltaRing::Setup {
    inline constexpr size_t kMaxExclusionPathLen = 240;
    inline constexpr wchar_t kExclusionRegSubkey[] = L"Software\\DeltaRing";

    // Exit codes returned by the elevated helper (`DeltaRingSetup.exe --exclude|--unexclude <dir>`).
    enum class ExclusionExitCode : int {
        Ok = 0,
        BadArgs = 1,               // Command line was not strictly `--exclude <dir>` or `--unexclude <dir>`.
        InvalidPath = 2,           // Directory failed canonical/reparse/drive/MCC/length/wildcard checks.
        InvalidScriptInput = 3,    // A target path failed script builder validation.
        RegistryError = 4,         // Failed to read or write HKLM\Software\DeltaRing.
        PowerShellLaunchFailed = 5,// Could not start System32 PowerShell.
        PowerShellFailed = 6,      // PowerShell exited non-zero.
        VerifyFailed = 7,          // Read-back of Get-MpPreference did not confirm expected state.
        Cancelled = 8,             // User cancelled the UAC prompt or dialog.
    };

    // Pure command line parser: accepts strictly 3 args where argv[1] is "--exclude" or "--unexclude".
    bool ParseExclusionCommandLine(int argc, wchar_t* const* argv, bool& out_add,
                                   std::wstring& out_dir) noexcept;

    // Rejects control characters (< 0x20 or 0x7F), wildcards (* ? [ ]), and paths > 240 chars.
    bool IsSafeExclusionPath(const std::wstring& path, std::string* out_error = nullptr) noexcept;

    // Pure function that builds the PowerShell script text for adding or removing exclusions.
    // Reads Get-MpPreference first, changes only what is needed, emits ADDED:/REMOVED: lines,
    // and reads Get-MpPreference back to verify the final state.
    bool BuildExclusionScript(bool add, const std::vector<std::wstring>& paths,
                              std::wstring& out_script, std::string* out_error = nullptr);

    // Encodes a PowerShell script as UTF-16LE base64 for -EncodedCommand.
    std::wstring EncodePowerShellCommand(const std::wstring& script);

    // Validates that dir is a real local MCC\Binaries\Win64 folder with no reparse points,
    // no wildcards or control chars, fixed drive, and both DLL paths <= 240 characters.
    bool ValidateExclusionDir(const std::wstring& dir, std::wstring& out_canonical,
                              std::string* out_error = nullptr) noexcept;

    // Builds the two exact exclusion paths (<dir>\WTSAPI32.dll, <dir>\DeltaRing.dll).
    std::vector<std::wstring> GetExclusionTargetPaths(const std::wstring& win64_dir);

    // Reads HKLM\Software\DeltaRing (no elevation needed) to see if we recorded exclusions.
    bool HasRecordedExclusions(const std::wstring& win64_dir = L"") noexcept;

    // Executes the elevated exclusion helper logic (called when launched with --exclude/--unexclude).
    int RunElevatedExclusionWorker(bool add, const std::wstring& dir) noexcept;

    enum class ExclusionOfferOutcome {
        Declined = 0,
        Added,
        Removed,
        Cancelled,
        Failed,
    };

    struct ExclusionOfferResult {
        ExclusionOfferOutcome outcome = ExclusionOfferOutcome::Declined;
        int exit_code = 0;
        std::wstring message;
    };

    // Shows the TaskDialogIndirect offer (or env-var driven dialog in test builds).
    // If accepted, launches the elevated helper (or writes script file in test builds).
    ExclusionOfferResult OfferAddExclusion(HWND parent, const std::wstring& win64_dir) noexcept;
    ExclusionOfferResult OfferRemoveExclusion(HWND parent, const std::wstring& win64_dir) noexcept;
}
