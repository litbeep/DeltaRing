#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace DeltaRing::Setup {
    inline constexpr wchar_t kMccExeName[] = L"MCC-Win64-Shipping.exe";
    inline constexpr wchar_t kMccStoreExeName[] = L"MCCWinStore-Win64-Shipping.exe";
    inline constexpr wchar_t kMccAppId[] = L"976730";
    inline constexpr wchar_t kDefaultRegSubkey[] = L"Software\\DeltaRing";

    struct GameLookupResult {
        bool found = false;
        bool is_microsoft_store = false;
        std::wstring win64_dir;
        std::wstring error;
    };

    // Pure Valve KeyValues parsers exposed for unit tests.
    std::vector<std::wstring> ParseLibraryFoldersVdf(std::string_view text);
    std::optional<std::wstring> ParseAppManifestInstallDir(std::string_view text);

    // Normalizes and validates a user-chosen or discovered folder.
    // Accepts MCC's Win64 directory or any of its parent folders down to Win64
    // (including a Steam library root containing steamapps\common\Halo The Master Chief Collection).
    GameLookupResult ResolveGameDir(const std::wstring& path) noexcept;

    // Reads/writes the user's manually chosen folder under HKCU\<reg_subkey> ("GameDir").
    std::optional<std::wstring> LoadRememberedGameDir(const wchar_t* reg_subkey = kDefaultRegSubkey) noexcept;
    bool SaveRememberedGameDir(const std::wstring& win64_dir,
                               const wchar_t* reg_subkey = kDefaultRegSubkey) noexcept;

    // Automatically finds MCC: checks remembered folder first, then Steam libraries.
    GameLookupResult FindGame(const wchar_t* reg_subkey = kDefaultRegSubkey) noexcept;

    // Checks whether any running MCC-Win64-Shipping.exe process is launched from win64_dir.
    bool IsGameRunningFromDir(const std::wstring& win64_dir) noexcept;

    // Returns canonical full path without trailing slash (except drive root).
    std::wstring CanonicalizePath(const std::wstring& path) noexcept;
    std::wstring JoinPath(const std::wstring& dir, const std::wstring& name);
}
