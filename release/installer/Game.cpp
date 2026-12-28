#include "installer/Game.h"

#include <Windows.h>
#include <TlHelp32.h>

#include <algorithm>
#include <cwctype>
#include <fstream>
#include <sstream>

namespace DeltaRing::Setup {
    namespace {
        std::wstring Utf8ToWide(std::string_view s) {
            if (s.empty())
                return {};
            const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                                                   nullptr, 0);
            if (needed <= 0)
                return {};
            std::wstring out(static_cast<size_t>(needed), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
            return out;
        }

        bool FileExists(const std::wstring& path) noexcept {
            const DWORD attrs = GetFileAttributesW(path.c_str());
            return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
        }

        bool DirExists(const std::wstring& path) noexcept {
            const DWORD attrs = GetFileAttributesW(path.c_str());
            return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
        }

        bool EqualsIgnoreCase(std::wstring_view a, std::wstring_view b) noexcept {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i) {
                if (std::towlower(a[i]) != std::towlower(b[i]))
                    return false;
            }
            return true;
        }

        bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b) noexcept {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i) {
                char ca = a[i];
                char cb = b[i];
                if (ca >= 'A' && ca <= 'Z')
                    ca = static_cast<char>(ca - 'A' + 'a');
                if (cb >= 'A' && cb <= 'Z')
                    cb = static_cast<char>(cb - 'A' + 'a');
                if (ca != cb)
                    return false;
            }
            return true;
        }

        std::string ReadFileUtf8(const std::wstring& path) {
            HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (h == INVALID_HANDLE_VALUE)
                return {};
            LARGE_INTEGER li{};
            if (!GetFileSizeEx(h, &li) || li.QuadPart <= 0 || li.QuadPart > 4 * 1024 * 1024) {
                CloseHandle(h);
                return {};
            }
            std::string buf(static_cast<size_t>(li.QuadPart), '\0');
            DWORD read = 0;
            const bool ok = ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &read, nullptr) != FALSE;
            CloseHandle(h);
            if (!ok)
                return {};
            buf.resize(read);
            return buf;
        }

        // Minimal Valve KeyValues token stream (quoted strings, braces, line comments).
        enum class TokKind { End, String, LBrace, RBrace };

        struct Tok {
            TokKind kind = TokKind::End;
            std::string text;
        };

        class VdfLexer {
        public:
            explicit VdfLexer(std::string_view src) : src_(src) {}

            Tok Next() {
                SkipWhitespaceAndComments();
                if (pos_ >= src_.size())
                    return {TokKind::End, {}};

                const char c = src_[pos_];
                if (c == '{') {
                    ++pos_;
                    return {TokKind::LBrace, {}};
                }
                if (c == '}') {
                    ++pos_;
                    return {TokKind::RBrace, {}};
                }
                if (c == '"') {
                    return ReadQuoted();
                }
                return ReadUnquoted();
            }

        private:
            void SkipWhitespaceAndComments() {
                while (pos_ < src_.size()) {
                    const char c = src_[pos_];
                    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                        ++pos_;
                    } else if (c == '/' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '/') {
                        pos_ += 2;
                        while (pos_ < src_.size() && src_[pos_] != '\n')
                            ++pos_;
                    } else {
                        break;
                    }
                }
            }

            Tok ReadQuoted() {
                ++pos_; // skip opening '"'
                std::string out;
                while (pos_ < src_.size()) {
                    const char c = src_[pos_++];
                    if (c == '"')
                        return {TokKind::String, std::move(out)};
                    if (c == '\\' && pos_ < src_.size()) {
                        const char esc = src_[pos_++];
                        switch (esc) {
                        case '\\': out.push_back('\\'); break;
                        case '"': out.push_back('"'); break;
                        case 'n': out.push_back('\n'); break;
                        case 't': out.push_back('\t'); break;
                        case 'r': out.push_back('\r'); break;
                        default: out.push_back(esc); break;
                        }
                    } else {
                        out.push_back(c);
                    }
                }
                return {TokKind::End, {}};
            }

            Tok ReadUnquoted() {
                std::string out;
                while (pos_ < src_.size()) {
                    const char c = src_[pos_];
                    if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '{' || c == '}' || c == '"')
                        break;
                    out.push_back(c);
                    ++pos_;
                }
                return {TokKind::String, std::move(out)};
            }

            std::string_view src_;
            size_t pos_ = 0;
        };

        void CollectLibraryPathsFromBlock(VdfLexer& lex, int depth, std::vector<std::wstring>& out) {
            while (true) {
                Tok key = lex.Next();
                if (key.kind == TokKind::End || key.kind == TokKind::RBrace)
                    return;
                if (key.kind != TokKind::String)
                    continue;

                Tok val = lex.Next();
                if (val.kind == TokKind::End)
                    return;
                if (val.kind == TokKind::LBrace) {
                    CollectLibraryPathsFromBlock(lex, depth + 1, out);
                } else if (val.kind == TokKind::String) {
                    if (depth == 1) {
                        // Legacy format: "1" "D:\SteamLibrary"
                        bool all_digits = !key.text.empty();
                        for (char ch : key.text) {
                            if (ch < '0' || ch > '9') {
                                all_digits = false;
                                break;
                            }
                        }
                        if (all_digits && !val.text.empty())
                            out.push_back(Utf8ToWide(val.text));
                    } else if (depth >= 2 && EqualsIgnoreCaseAscii(key.text, "path")) {
                        if (!val.text.empty())
                            out.push_back(Utf8ToWide(val.text));
                    }
                }
            }
        }

        std::optional<std::wstring> ReadRegistryString(HKEY root, const wchar_t* subkey,
                                                       const wchar_t* value_name,
                                                       REGSAM wow_flags = 0) noexcept {
            HKEY hkey = nullptr;
            if (RegOpenKeyExW(root, subkey, 0, KEY_READ | wow_flags, &hkey) != ERROR_SUCCESS)
                return std::nullopt;

            DWORD type = 0;
            DWORD size = 0;
            LONG res = RegQueryValueExW(hkey, value_name, nullptr, &type, nullptr, &size);
            if (res != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || size == 0) {
                RegCloseKey(hkey);
                return std::nullopt;
            }

            std::wstring buf(size / sizeof(wchar_t), L'\0');
            res = RegQueryValueExW(hkey, value_name, nullptr, &type,
                                   reinterpret_cast<LPBYTE>(buf.data()), &size);
            RegCloseKey(hkey);
            if (res != ERROR_SUCCESS)
                return std::nullopt;

            while (!buf.empty() && buf.back() == L'\0')
                buf.pop_back();
            if (buf.empty())
                return std::nullopt;
            return buf;
        }

        void AddUniqueDir(std::vector<std::wstring>& list, const std::wstring& dir) {
            if (dir.empty())
                return;
            const std::wstring canon = CanonicalizePath(dir);
            for (const auto& existing : list) {
                if (EqualsIgnoreCase(existing, canon))
                    return;
            }
            list.push_back(canon);
        }

        std::vector<std::wstring> GetSteamRoots() {
            std::vector<std::wstring> roots;
            if (auto p = ReadRegistryString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath"))
                AddUniqueDir(roots, *p);
            if (auto p = ReadRegistryString(HKEY_LOCAL_MACHINE, L"Software\\Valve\\Steam", L"InstallPath",
                                            KEY_WOW64_32KEY))
                AddUniqueDir(roots, *p);
            if (auto p = ReadRegistryString(HKEY_LOCAL_MACHINE, L"Software\\Valve\\Steam", L"InstallPath"))
                AddUniqueDir(roots, *p);
            return roots;
        }
    }

    std::wstring JoinPath(const std::wstring& dir, const std::wstring& name) {
        if (dir.empty())
            return name;
        std::wstring out = dir;
        if (out.back() != L'\\' && out.back() != L'/')
            out.push_back(L'\\');
        out += name;
        return out;
    }

    std::wstring CanonicalizePath(const std::wstring& path) noexcept {
        if (path.empty())
            return {};
        try {
            std::wstring normalized = path;
            for (auto& ch : normalized) {
                if (ch == L'/')
                    ch = L'\\';
            }

            DWORD needed = GetFullPathNameW(normalized.c_str(), 0, nullptr, nullptr);
            if (needed == 0)
                return normalized;

            std::wstring out(needed, L'\0');
            DWORD len = GetFullPathNameW(normalized.c_str(), needed, out.data(), nullptr);
            if (len == 0)
                return normalized;
            out.resize(len);

            while (out.size() > 3 && (out.back() == L'\\' || out.back() == L'/'))
                out.pop_back();
            return out;
        } catch (...) {
            return path;
        }
    }

    std::vector<std::wstring> ParseLibraryFoldersVdf(std::string_view text) {
        std::vector<std::wstring> raw_paths;
        VdfLexer lex(text);
        Tok root_key = lex.Next();
        if (root_key.kind == TokKind::String) {
            Tok open = lex.Next();
            if (open.kind == TokKind::LBrace)
                CollectLibraryPathsFromBlock(lex, 1, raw_paths);
        } else if (root_key.kind == TokKind::LBrace) {
            CollectLibraryPathsFromBlock(lex, 1, raw_paths);
        }

        std::vector<std::wstring> out;
        for (const auto& p : raw_paths) {
            std::wstring norm = p;
            for (auto& ch : norm) {
                if (ch == L'/')
                    ch = L'\\';
            }
            while (norm.size() > 3 && norm.back() == L'\\')
                norm.pop_back();

            bool dup = false;
            for (const auto& e : out) {
                if (EqualsIgnoreCase(e, norm)) {
                    dup = true;
                    break;
                }
            }
            if (!dup && !norm.empty())
                out.push_back(std::move(norm));
        }
        return out;
    }

    std::optional<std::wstring> ParseAppManifestInstallDir(std::string_view text) {
        VdfLexer lex(text);
        Tok root = lex.Next();
        if (root.kind != TokKind::String)
            return std::nullopt;
        Tok open = lex.Next();
        if (open.kind != TokKind::LBrace)
            return std::nullopt;

        while (true) {
            Tok key = lex.Next();
            if (key.kind == TokKind::End || key.kind == TokKind::RBrace)
                return std::nullopt;
            if (key.kind != TokKind::String)
                continue;
            Tok val = lex.Next();
            if (val.kind == TokKind::End)
                return std::nullopt;
            if (val.kind == TokKind::LBrace) {
                int depth = 1;
                while (depth > 0) {
                    Tok inner = lex.Next();
                    if (inner.kind == TokKind::End)
                        return std::nullopt;
                    if (inner.kind == TokKind::LBrace)
                        ++depth;
                    else if (inner.kind == TokKind::RBrace)
                        --depth;
                }
            } else if (val.kind == TokKind::String && EqualsIgnoreCaseAscii(key.text, "installdir")) {
                if (val.text.empty())
                    return std::nullopt;
                return Utf8ToWide(val.text);
            }
        }
    }

    GameLookupResult ResolveGameDir(const std::wstring& path) noexcept {
        GameLookupResult result{};
        if (path.empty()) {
            result.error = L"Halo: The Master Chief Collection wasn't found";
            return result;
        }

        try {
            const std::wstring base = CanonicalizePath(path);
            if (!DirExists(base)) {
                result.error = L"The selected folder does not exist.";
                return result;
            }

            const std::wstring suffixes[] = {
                L"",
                L"Win64",
                L"Binaries\\Win64",
                L"MCC\\Binaries\\Win64",
                L"steamapps\\common\\Halo The Master Chief Collection\\MCC\\Binaries\\Win64",
            };

            for (const auto& suffix : suffixes) {
                const std::wstring candidate = suffix.empty() ? base : JoinPath(base, suffix);
                if (FileExists(JoinPath(candidate, kMccStoreExeName))) {
                    result.is_microsoft_store = true;
                    result.error = L"The Microsoft Store edition isn't supported. Choose the Steam installation.";
                    return result;
                }
                if (FileExists(JoinPath(candidate, kMccExeName))) {
                    result.found = true;
                    result.win64_dir = CanonicalizePath(candidate);
                    return result;
                }
            }

            // Also check for Store edition marker in base or Content\...
            if (FileExists(JoinPath(base, L"Content\\MCC\\Binaries\\Win64\\MCCWinStore-Win64-Shipping.exe"))) {
                result.is_microsoft_store = true;
                result.error = L"The Microsoft Store edition isn't supported. Choose the Steam installation.";
                return result;
            }

            result.error = L"MCC-Win64-Shipping.exe wasn't found in that folder.";
            return result;
        } catch (...) {
            result.error = L"Couldn't check that folder.";
            return result;
        }
    }

    std::optional<std::wstring> LoadRememberedGameDir(const wchar_t* reg_subkey) noexcept {
        return ReadRegistryString(HKEY_CURRENT_USER, reg_subkey, L"GameDir");
    }

    bool SaveRememberedGameDir(const std::wstring& win64_dir, const wchar_t* reg_subkey) noexcept {
        if (win64_dir.empty())
            return false;
        HKEY hkey = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, reg_subkey, 0, nullptr, 0, KEY_SET_VALUE, nullptr,
                            &hkey, nullptr) != ERROR_SUCCESS) {
            return false;
        }
        const DWORD bytes = static_cast<DWORD>((win64_dir.size() + 1) * sizeof(wchar_t));
        const LONG res = RegSetValueExW(hkey, L"GameDir", 0, REG_SZ,
                                        reinterpret_cast<const BYTE*>(win64_dir.c_str()), bytes);
        RegCloseKey(hkey);
        return res == ERROR_SUCCESS;
    }

    GameLookupResult FindGame(const wchar_t* reg_subkey) noexcept {
        try {
            if (auto remembered = LoadRememberedGameDir(reg_subkey)) {
                auto resolved = ResolveGameDir(*remembered);
                if (resolved.found)
                    return resolved;
            }

            std::vector<std::wstring> libraries;
            for (const auto& steam_root : GetSteamRoots()) {
                AddUniqueDir(libraries, steam_root);
                const std::wstring vdf_path = JoinPath(steam_root, L"steamapps\\libraryfolders.vdf");
                const std::string vdf_text = ReadFileUtf8(vdf_path);
                if (!vdf_text.empty()) {
                    for (const auto& lib : ParseLibraryFoldersVdf(vdf_text))
                        AddUniqueDir(libraries, lib);
                }
            }

            for (const auto& lib : libraries) {
                const std::wstring acf_path =
                    JoinPath(lib, std::wstring(L"steamapps\\appmanifest_") + kMccAppId + L".acf");
                const std::string acf_text = ReadFileUtf8(acf_path);
                if (!acf_text.empty()) {
                    if (auto install_dir = ParseAppManifestInstallDir(acf_text)) {
                        const std::wstring game_root =
                            JoinPath(JoinPath(lib, L"steamapps\\common"), *install_dir);
                        auto resolved = ResolveGameDir(game_root);
                        if (resolved.found)
                            return resolved;
                    }
                }

                // Fallback: default MCC folder name inside the library
                const std::wstring default_root =
                    JoinPath(lib, L"steamapps\\common\\Halo The Master Chief Collection");
                auto resolved = ResolveGameDir(default_root);
                if (resolved.found)
                    return resolved;
            }
        } catch (...) {
        }

        GameLookupResult not_found{};
        not_found.error = L"Halo: The Master Chief Collection wasn't found";
        return not_found;
    }

    bool IsGameRunningFromDir(const std::wstring& win64_dir) noexcept {
        if (win64_dir.empty())
            return false;

        const std::wstring expected = CanonicalizePath(JoinPath(win64_dir, kMccExeName));

        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE)
            return false;

        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        bool running = false;

        if (Process32FirstW(snap, &entry)) {
            do {
                if (!EqualsIgnoreCase(entry.szExeFile, kMccExeName))
                    continue;

                HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
                if (!proc)
                    continue;

                wchar_t image[MAX_PATH * 4]{};
                DWORD size = static_cast<DWORD>(std::size(image));
                if (QueryFullProcessImageNameW(proc, 0, image, &size)) {
                    const std::wstring actual = CanonicalizePath(std::wstring(image, size));
                    if (EqualsIgnoreCase(actual, expected))
                        running = true;
                }
                CloseHandle(proc);
                if (running)
                    break;
            } while (Process32NextW(snap, &entry));
        }

        CloseHandle(snap);
        return running;
    }
}
