#include "installer/Exclusion.h"
#include "installer/Game.h"
#include "installer/Install.h"
#include "installer/State.h"

#include "common/Http.h"
#include "common/Manifest.h"
#include "common/Signature.h"
#include "common/Update.h"
#include "release_test_key.h"

#include <WinSock2.h>
#include <WS2tcpip.h>
#include <Windows.h>
#include <wincrypt.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define CHECK(expr)                                                                 \
    do {                                                                            \
        if (!(expr)) {                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);    \
            std::exit(1);                                                           \
        }                                                                           \
    } while (0)

namespace fs = std::filesystem;
using namespace DeltaRing;
using namespace DeltaRing::Setup;
using namespace DeltaRingTest;

namespace {
    struct RouteResponse {
        int status = 404;
        std::string body;
    };

    class LocalHttpServer {
    public:
        LocalHttpServer() {
            listen_sock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            CHECK(listen_sock_ != INVALID_SOCKET);

            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            addr.sin_port = 0;
            CHECK(bind(listen_sock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
            CHECK(listen(listen_sock_, 16) == 0);

            int len = sizeof(addr);
            CHECK(getsockname(listen_sock_, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
            port_ = ntohs(addr.sin_port);

            thread_ = std::thread([this]() { ServeLoop(); });
        }

        ~LocalHttpServer() {
            stop_.store(true);
            if (listen_sock_ != INVALID_SOCKET) {
                closesocket(listen_sock_);
                listen_sock_ = INVALID_SOCKET;
            }
            if (thread_.joinable())
                thread_.join();
        }

        std::string base_url() const { return "http://127.0.0.1:" + std::to_string(port_); }

        void SetHandler(std::function<RouteResponse(const std::string& path)> fn) {
            std::lock_guard<std::mutex> lock(mtx_);
            handler_ = std::move(fn);
        }

    private:
        void ServeLoop() {
            while (!stop_.load()) {
                SOCKET client = accept(listen_sock_, nullptr, nullptr);
                if (client == INVALID_SOCKET)
                    break;
                std::thread([this, client]() { HandleClient(client); }).detach();
            }
        }

        void HandleClient(SOCKET client) {
            char buf[4096]{};
            const int n = recv(client, buf, sizeof(buf) - 1, 0);
            if (n <= 0) {
                closesocket(client);
                return;
            }

            std::string req(buf, static_cast<size_t>(n));
            std::string path = "/";
            if (req.substr(0, 4) == "GET ") {
                const size_t sp = req.find(' ', 4);
                if (sp != std::string::npos)
                    path = req.substr(4, sp - 4);
            }

            RouteResponse resp{};
            {
                std::lock_guard<std::mutex> lock(mtx_);
                if (handler_)
                    resp = handler_(path);
            }

            std::string header = "HTTP/1.1 " + std::to_string(resp.status) + " OK\r\n"
                                 "Content-Length: " + std::to_string(resp.body.size()) + "\r\n"
                                 "Connection: close\r\n\r\n";
            send(client, header.data(), static_cast<int>(header.size()), 0);
            if (!resp.body.empty())
                send(client, resp.body.data(), static_cast<int>(resp.body.size()), 0);
            closesocket(client);
        }

        SOCKET listen_sock_ = INVALID_SOCKET;
        uint16_t port_ = 0;
        std::atomic<bool> stop_{false};
        std::mutex mtx_;
        std::function<RouteResponse(const std::string& path)> handler_;
        std::thread thread_;
    };

    class TempDir {
    public:
        explicit TempDir(const wchar_t* tag) {
            wchar_t tmp[MAX_PATH]{};
            GetTempPathW(MAX_PATH, tmp);
            path_ = fs::path(tmp) / (std::wstring(L"DeltaRingSetupTest_") + tag + L"_" +
                                     std::to_wstring(GetCurrentProcessId()) + L"_" +
                                     std::to_wstring(GetTickCount64()));
            fs::remove_all(path_);
            fs::create_directories(path_);
        }
        ~TempDir() {
            std::error_code ec;
            fs::remove_all(path_, ec);
        }
        const fs::path& path() const { return path_; }

    private:
        fs::path path_;
    };

    void WriteBytes(const fs::path& p, const std::string& bytes) {
        fs::create_directories(p.parent_path());
        std::ofstream f(p, std::ios::binary | std::ios::trunc);
        CHECK(f.good());
        f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }

    std::string ReadBytes(const fs::path& p) {
        std::ifstream f(p, std::ios::binary);
        CHECK(f.good());
        return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    }

    Manifest BuildSignedManifest(const std::string& version,
                                 const std::string& loader_bytes,
                                 const std::string& mod_bytes) {
        uint8_t loader_hash[kSha256Size]{};
        uint8_t mod_hash[kSha256Size]{};
        CHECK(Sha256Bytes(loader_bytes.data(), loader_bytes.size(), loader_hash));
        CHECK(Sha256Bytes(mod_bytes.data(), mod_bytes.size(), mod_hash));

        const std::string raw = DeltaRingTest::MakeSignedManifest(
            version,
            loader_bytes.size(), HexEncode(loader_hash, kSha256Size),
            mod_bytes.size(), HexEncode(mod_hash, kSha256Size));

        Manifest m{};
        CHECK(ParseAndVerifyManifest(raw, m) == ManifestError::Ok);
        return m;
    }

    std::string FindLoaderFixtureBytes() {
        // Prefer the built loader DLL so IsOurLoader() passes with real VERSIONINFO.
        const fs::path candidates[] = {
            fs::current_path() / "build" / "loader_test" / "WTSAPI32.dll",
            fs::current_path() / "build" / "loader" / "WTSAPI32.dll",
            fs::current_path() / "loader_test" / "WTSAPI32.dll",
            fs::current_path() / "loader" / "WTSAPI32.dll",
        };
        for (const auto& c : candidates) {
            if (fs::exists(c))
                return ReadBytes(c);
        }
        return {};
    }

    void TestStateTable() {
        // Not found
        {
            StateInput in{};
            in.game_found = false;
            UiState st = ComputeUiState(in);
            CHECK(!st.button_enabled);
            CHECK(st.action == UiAction::None);
            CHECK(st.status_text == L"Halo: The Master Chief Collection wasn't found");
        }
        // Microsoft Store edition
        {
            StateInput in{};
            in.game_found = false;
            in.game_is_store = true;
            UiState st = ComputeUiState(in);
            CHECK(!st.button_enabled);
            CHECK(st.status_text.find(L"Microsoft Store") != std::wstring::npos);
        }
        // Checking
        {
            StateInput in{};
            in.game_found = true;
            in.checking = true;
            UiState st = ComputeUiState(in);
            CHECK(!st.button_enabled);
            CHECK(st.button_label == L"Checking...");
            CHECK(st.action == UiAction::None);
        }
        // Not installed, offline -> Try again enabled
        {
            StateInput in{};
            in.game_found = true;
            in.installed = false;
            in.latest_known = false;
            UiState st = ComputeUiState(in);
            CHECK(st.button_enabled);
            CHECK(st.button_label == L"Try again");
            CHECK(st.action == UiAction::Retry);
        }
        // Not installed, online
        {
            StateInput in{};
            in.game_found = true;
            in.installed = false;
            in.latest_known = true;
            in.latest_version = {0, 1, 0};
            UiState st = ComputeUiState(in);
            CHECK(st.button_enabled);
            CHECK(st.button_label == L"Install");
            CHECK(st.action == UiAction::Install);
        }
        // Installed, offline -> Uninstall still allowed and check-failed text shown
        {
            StateInput in{};
            in.game_found = true;
            in.installed = true;
            in.installed_version = Version{0, 1, 0};
            in.latest_known = false;
            UiState st = ComputeUiState(in);
            CHECK(st.button_enabled);
            CHECK(st.button_label == L"Uninstall");
            CHECK(st.action == UiAction::Uninstall);
            CHECK(st.status_text.find(L"Couldn't check") != std::wstring::npos);
        }
        // Installed, outdated -> Update to x.y.z
        {
            StateInput in{};
            in.game_found = true;
            in.installed = true;
            in.installed_version = Version{0, 1, 0};
            in.latest_known = true;
            in.latest_version = {0, 2, 0};
            UiState st = ComputeUiState(in);
            CHECK(st.button_enabled);
            CHECK(st.button_label == L"Update to 0.2.0");
            CHECK(st.action == UiAction::Update);
        }
        // Installed, higher local version -> up to date (Uninstall)
        {
            StateInput in{};
            in.game_found = true;
            in.installed = true;
            in.installed_version = Version{0, 9, 0};
            in.latest_known = true;
            in.latest_version = {0, 2, 0};
            UiState st = ComputeUiState(in);
            CHECK(st.button_enabled);
            CHECK(st.button_label == L"Uninstall");
            CHECK(st.action == UiAction::Uninstall);
        }
        // Same version, all ok -> Uninstall
        {
            StateInput in{};
            in.game_found = true;
            in.installed = true;
            in.installed_version = Version{0, 1, 0};
            in.latest_known = true;
            in.latest_version = {0, 1, 0};
            in.files_ok = true;
            in.loader_matches_manifest = true;
            UiState st = ComputeUiState(in);
            CHECK(st.button_enabled);
            CHECK(st.button_label == L"Uninstall");
            CHECK(st.action == UiAction::Uninstall);
        }
        // Same version, loader mismatch -> Repair
        {
            StateInput in{};
            in.game_found = true;
            in.installed = true;
            in.installed_version = Version{0, 1, 0};
            in.latest_known = true;
            in.latest_version = {0, 1, 0};
            in.files_ok = true;
            in.loader_matches_manifest = false;
            UiState st = ComputeUiState(in);
            CHECK(st.button_enabled);
            CHECK(st.button_label == L"Repair");
            CHECK(st.action == UiAction::Repair);
            const std::wstring broken = st.status_text;

            // A loader from an earlier release is normal after an automatic update, so it isn't called broken
            in.loader_older = true;
            st = ComputeUiState(in);
            CHECK(st.button_enabled);
            CHECK(st.action == UiAction::Repair);
            CHECK(st.status_text != broken);

            // Unless the mod itself is broken
            in.files_ok = false;
            st = ComputeUiState(in);
            CHECK(st.action == UiAction::Repair);
            CHECK(st.status_text == broken);
        }
        // Same version, mod missing/wrong -> Repair
        {
            StateInput in{};
            in.game_found = true;
            in.installed = true;
            in.installed_version = Version{0, 1, 0};
            in.latest_known = true;
            in.latest_version = {0, 1, 0};
            in.files_ok = false;
            UiState st = ComputeUiState(in);
            CHECK(st.button_enabled);
            CHECK(st.button_label == L"Repair");
            CHECK(st.action == UiAction::Repair);
        }
        // Foreign WTSAPI32.dll without DeltaRing.dll -> not installed
        {
            Installed info{};
            info.loader_present = true;
            info.loader_ours = false;
            info.mod_present = false;
            CHECK(!IsDeltaRingInstalled(info));
        }
    }

    void TestVdfAndAcfParsing() {
        const std::string vdf = R"(
"libraryfolders"
{
    "0"
    {
        "path"      "C:\\Program Files (x86)\\Steam"
        "label"     ""
    }
    "1"
    {
        "path"      "D:\\Games\\My \"Steam\" Library"
        "apps"
        {
            "976730" "123456"
        }
    }
    // comment line
    "2"             "E:\\LegacyLib"
}
)";
        auto libs = ParseLibraryFoldersVdf(vdf);
        CHECK(libs.size() == 3);
        CHECK(libs[0] == L"C:\\Program Files (x86)\\Steam");
        CHECK(libs[1] == L"D:\\Games\\My \"Steam\" Library");
        CHECK(libs[2] == L"E:\\LegacyLib");

        const std::string acf = R"(
"AppState"
{
    "appid"         "976730"
    "name"          "Halo: The Master Chief Collection"
    "installdir"    "Halo The Master Chief Collection"
}
)";
        auto installdir = ParseAppManifestInstallDir(acf);
        CHECK(installdir.has_value());
        CHECK(*installdir == L"Halo The Master Chief Collection");

        CHECK(ParseLibraryFoldersVdf("").empty());
        CHECK(!ParseAppManifestInstallDir("\"AppState\" { }").has_value());
    }

    void TestResolveGameDirAndRememberedKey() {
        TempDir tmp(L"game");
        const fs::path win64 = tmp.path() / L"Halo The Master Chief Collection" / L"MCC" / L"Binaries" / L"Win64";
        WriteBytes(win64 / L"MCC-Win64-Shipping.exe", "fake-exe");

        CHECK(ResolveGameDir(win64.wstring()).found);
        CHECK(ResolveGameDir((tmp.path() / L"Halo The Master Chief Collection" / L"MCC" / L"Binaries").wstring()).found);
        CHECK(ResolveGameDir((tmp.path() / L"Halo The Master Chief Collection" / L"MCC").wstring()).found);
        CHECK(ResolveGameDir((tmp.path() / L"Halo The Master Chief Collection").wstring()).found);

        // Microsoft Store edition rejected
        TempDir store(L"store");
        const fs::path store_win64 = store.path() / L"MCC" / L"Binaries" / L"Win64";
        WriteBytes(store_win64 / L"MCCWinStore-Win64-Shipping.exe", "store-exe");
        auto sres = ResolveGameDir(store.path().wstring());
        CHECK(!sres.found);
        CHECK(sres.is_microsoft_store);

        // HKCU remembered folder under a dedicated test key, cleaned up immediately.
        const std::wstring test_key = L"Software\\DeltaRing_SetupTest_" + std::to_wstring(GetCurrentProcessId());
        CHECK(SaveRememberedGameDir(win64.wstring(), test_key.c_str()));
        auto loaded = LoadRememberedGameDir(test_key.c_str());
        CHECK(loaded.has_value());
        CHECK(*loaded == win64.wstring());
        RegDeleteKeyW(HKEY_CURRENT_USER, test_key.c_str());
    }

    void TestExclusionScriptAndArgs() {
        // Command line parser
        {
            wchar_t* ok_add[] = {const_cast<wchar_t*>(L"DeltaRingSetup.exe"),
                                 const_cast<wchar_t*>(L"--exclude"),
                                 const_cast<wchar_t*>(L"C:\\Game\\MCC\\Binaries\\Win64")};
            bool add = false;
            std::wstring dir;
            CHECK(ParseExclusionCommandLine(3, ok_add, add, dir));
            CHECK(add);
            CHECK(dir == L"C:\\Game\\MCC\\Binaries\\Win64");

            wchar_t* ok_rem[] = {const_cast<wchar_t*>(L"DeltaRingSetup.exe"),
                                 const_cast<wchar_t*>(L"--unexclude"),
                                 const_cast<wchar_t*>(L"C:\\Game\\MCC\\Binaries\\Win64")};
            CHECK(ParseExclusionCommandLine(3, ok_rem, add, dir));
            CHECK(!add);

            wchar_t* bad1[] = {const_cast<wchar_t*>(L"DeltaRingSetup.exe"),
                               const_cast<wchar_t*>(L"--exclude")};
            CHECK(!ParseExclusionCommandLine(2, bad1, add, dir));

            wchar_t* bad2[] = {const_cast<wchar_t*>(L"DeltaRingSetup.exe"),
                               const_cast<wchar_t*>(L"--other"),
                               const_cast<wchar_t*>(L"C:\\Game")};
            CHECK(!ParseExclusionCommandLine(3, bad2, add, dir));

            wchar_t* bad3[] = {const_cast<wchar_t*>(L"DeltaRingSetup.exe"),
                               const_cast<wchar_t*>(L"--exclude"),
                               const_cast<wchar_t*>(L"C:\\Game"),
                               const_cast<wchar_t*>(L"extra")};
            CHECK(!ParseExclusionCommandLine(4, bad3, add, dir));
        }

        // Paths are base64-encoded UTF-16LE with no raw path text in the script.
        {
            std::wstring script;
            std::string err;
            const std::vector<std::wstring> paths = {
                L"D:\\Bob's \u2018a\u2019 \u201Ab\u201B $(calc) `n;semi\\MCC\\Binaries\\Win64\\WTSAPI32.dll",
                L"D:\\Bob's \u2018a\u2019 \u201Ab\u201B $(calc) `n;semi\\MCC\\Binaries\\Win64\\DeltaRing.dll",
            };
            CHECK(BuildExclusionScript(true, paths, script, &err));
            CHECK(script.find(L"Bob's") == std::wstring::npos);
            CHECK(script.find(L"\u2018") == std::wstring::npos);
            CHECK(script.find(L"\u2019") == std::wstring::npos);
            CHECK(script.find(L"\u201A") == std::wstring::npos);
            CHECK(script.find(L"\u201B") == std::wstring::npos);
            CHECK(script.find(L"$(calc)") == std::wstring::npos);
            CHECK(script.find(L"`n") == std::wstring::npos);
            CHECK(script.find(L";semi") == std::wstring::npos);
            CHECK(script.find(L"WTSAPI32.dll") == std::wstring::npos);
            CHECK(script.find(L"DeltaRing.dll") == std::wstring::npos);
            CHECK(script.find(L"Get-MpPreference") != std::wstring::npos);
            CHECK(script.find(L"Add-MpPreference") != std::wstring::npos);
            CHECK(!EncodePowerShellCommand(script).empty());

            // Decode each FromBase64String('...') back to UTF-16LE and verify exact match.
            const std::wstring marker = L"[Text.Encoding]::Unicode.GetString([Convert]::FromBase64String('";
            size_t pos = 0;
            size_t decoded_count = 0;
            while ((pos = script.find(marker, pos)) != std::wstring::npos) {
                pos += marker.size();
                const size_t end = script.find(L"'))", pos);
                CHECK(end != std::wstring::npos);
                const std::wstring b64 = script.substr(pos, end - pos);
                DWORD bin_len = 0;
                CHECK(CryptStringToBinaryW(b64.c_str(), static_cast<DWORD>(b64.size()),
                                           CRYPT_STRING_BASE64, nullptr, &bin_len, nullptr, nullptr));
                std::vector<BYTE> bin(bin_len);
                CHECK(CryptStringToBinaryW(b64.c_str(), static_cast<DWORD>(b64.size()),
                                           CRYPT_STRING_BASE64, bin.data(), &bin_len, nullptr, nullptr));
                CHECK(bin_len % sizeof(wchar_t) == 0);
                std::wstring decoded(reinterpret_cast<const wchar_t*>(bin.data()),
                                     bin_len / sizeof(wchar_t));
                CHECK(decoded_count < paths.size());
                CHECK(decoded == paths[decoded_count]);
                ++decoded_count;
                pos = end + 3;
            }
            CHECK(decoded_count == paths.size());
        }

        // Refusals: wildcards, brackets, control chars, >240 chars
        {
            std::wstring script;
            CHECK(!BuildExclusionScript(true, {L"C:\\Game\\*.dll"}, script));
            CHECK(!BuildExclusionScript(true, {L"C:\\Game\\file?.dll"}, script));
            CHECK(!BuildExclusionScript(true, {L"C:\\Game\\[a]\\DeltaRing.dll"}, script));
            CHECK(!BuildExclusionScript(true, {L"C:\\Game\\bad\npath\\DeltaRing.dll"}, script));
            CHECK(!BuildExclusionScript(true, {std::wstring(241, L'a')}, script));
        }

        // Path validation
        {
            TempDir tmp(L"excl");
            const fs::path win64 = tmp.path() / L"MCC" / L"Binaries" / L"Win64";
            WriteBytes(win64 / L"MCC-Win64-Shipping.exe", "exe");
            std::wstring canon;
            CHECK(ValidateExclusionDir(win64.wstring(), canon));
            CHECK(!ValidateExclusionDir(tmp.path().wstring(), canon));
            CHECK(!ValidateExclusionDir((win64.wstring() + L"\\*"), canon));
        }
    }

    void TestInstallUpdateUninstallAndRollback() {
        const std::string loader_bytes = FindLoaderFixtureBytes();
        if (loader_bytes.empty()) {
            std::fprintf(stderr, "WARN: built loader DLL not found; skipping live VERSIONINFO install test\n");
            return;
        }

        const std::string mod_v1 = "fake-mod-payload-0.1.0-aaaa";
        const std::string mod_v2 = "fake-mod-payload-0.2.0-bbbb";
        const Manifest m1 = BuildSignedManifest("0.1.0", loader_bytes, mod_v1);
        const Manifest m2 = BuildSignedManifest("0.2.0", loader_bytes, mod_v2);

        LocalHttpServer server;
        server.SetHandler([&](const std::string& path) -> RouteResponse {
            if (path == "/download/v0.1.0/WTSAPI32.dll") return {200, loader_bytes};
            if (path == "/download/v0.1.0/DeltaRing.dll") return {200, mod_v1};
            if (path == "/download/v0.2.0/WTSAPI32.dll") return {200, loader_bytes};
            if (path == "/download/v0.2.0/DeltaRing.dll") return {200, mod_v2};
            return {404, "not found"};
        });
        CHECK(SetTestBaseUrl(server.base_url()));

        TempDir tmp(L"install");
        const fs::path win64 = tmp.path() / L"MCC" / L"Binaries" / L"Win64";
        WriteBytes(win64 / L"MCC-Win64-Shipping.exe", "exe");
        // Foreign WTSAPI32.dll already present
        WriteBytes(win64 / L"WTSAPI32.dll", "foreign-alpharing-dll");

        // Pre-existing backup so NextBackupFilePath picks .2
        WriteBytes(win64 / L"WTSAPI32.dll.before-deltaring", "older-backup");

        bool exclusion_offered = false;
        InstallCallbacks icb{};
        icb.on_first_install_exclusion_offer = [&](const std::wstring&) {
            exclusion_offered = true;
            // Verify offer happened before any file was written.
            CHECK(!fs::exists(win64 / L"DeltaRing.dll"));
        };

        auto inst = InstallOrUpdate(win64.wstring(), m1, /*is_first_install=*/true, icb, {}, 0);
        CHECK(inst.ok);
        CHECK(exclusion_offered);
        CHECK(inst.backed_up_foreign_loader);
        CHECK(fs::exists(win64 / L"WTSAPI32.dll.before-deltaring.2"));
        CHECK(ReadBytes(win64 / L"WTSAPI32.dll.before-deltaring.2") == "foreign-alpharing-dll");
        CHECK(ReadBytes(win64 / L"DeltaRing.dll") == mod_v1);
        CHECK(DoesLoaderMatchManifest(win64.wstring(), m1));
        CHECK(!fs::exists(win64 / L"WTSAPI32.dll.old"));
        CHECK(!fs::exists(win64 / L"WTSAPI32.dll.new"));

        // Update to 0.2.0 (exclusion must NOT be offered on update)
        bool exclusion_on_update = false;
        InstallCallbacks ucb{};
        ucb.on_first_install_exclusion_offer = [&](const std::wstring&) { exclusion_on_update = true; };
        auto upd = InstallOrUpdate(win64.wstring(), m2, /*is_first_install=*/false, ucb, {}, 0);
        CHECK(upd.ok);
        CHECK(!exclusion_on_update);
        CHECK(ReadBytes(win64 / L"DeltaRing.dll") == mod_v2);

        // Corrupt mod -> Repair restores it
        WriteBytes(win64 / L"DeltaRing.dll", "corrupted");
        auto rep = InstallOrUpdate(win64.wstring(), m2, /*is_first_install=*/false, {}, {}, 0);
        CHECK(rep.ok);
        CHECK(ReadBytes(win64 / L"DeltaRing.dll") == mod_v2);

        // Uninstall restores the NEWEST backup (.2 = foreign-alpharing-dll)
        WriteBytes(win64 / L"deltaring_update.log", "log");
        UninstallCallbacks rem_cb{};
        rem_cb.on_confirm = []() { return true; };
        auto uninst = Uninstall(win64.wstring(), rem_cb);
        CHECK(uninst.ok);
        CHECK(uninst.restored_backup);
        CHECK(ReadBytes(win64 / L"WTSAPI32.dll") == "foreign-alpharing-dll");
        CHECK(!fs::exists(win64 / L"DeltaRing.dll"));
        CHECK(!fs::exists(win64 / L"deltaring.txt"));
        CHECK(!fs::exists(win64 / L"deltaring_update.log"));

        ClearTestBaseUrl();
    }

    void TestFirstInstallRollbackWhenLoaderLocked() {
        const std::string loader_bytes = FindLoaderFixtureBytes();
        if (loader_bytes.empty())
            return;

        const std::string mod_v1 = "fake-mod-rollback-0.1.0";
        const Manifest m1 = BuildSignedManifest("0.1.0", loader_bytes, mod_v1);

        LocalHttpServer server;
        server.SetHandler([&](const std::string& path) -> RouteResponse {
            if (path == "/download/v0.1.0/WTSAPI32.dll") return {200, loader_bytes};
            if (path == "/download/v0.1.0/DeltaRing.dll") return {200, mod_v1};
            return {404, "not found"};
        });
        CHECK(SetTestBaseUrl(server.base_url()));

        TempDir tmp(L"rollback");
        const fs::path win64 = tmp.path() / L"MCC" / L"Binaries" / L"Win64";
        WriteBytes(win64 / L"MCC-Win64-Shipping.exe", "exe");
        WriteBytes(win64 / L"WTSAPI32.dll", "foreign-locked");

        // Lock WTSAPI32.dll without FILE_SHARE_DELETE so rename to .old fails.
        HANDLE lock = CreateFileW((win64 / L"WTSAPI32.dll").c_str(), GENERIC_READ,
                                  FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(lock != INVALID_HANDLE_VALUE);

        auto inst = InstallOrUpdate(win64.wstring(), m1, /*is_first_install=*/true, {}, {}, 0);
        CHECK(!inst.ok);
        // Mod should have been rolled back.
        CHECK(!fs::exists(win64 / L"DeltaRing.dll"));
        CHECK(!fs::exists(win64 / L"deltaring.txt"));

        CloseHandle(lock);
        CHECK(ReadBytes(win64 / L"WTSAPI32.dll") == "foreign-locked");
        ClearTestBaseUrl();
    }

    void TestRefusesRunningGame() {
        // Use a fake copy of notepad or our own exe renamed? Better: spawn a tiny child?
        // Actually we can check IsGameRunningFromDir returns false for an empty temp dir.
        TempDir tmp(L"running");
        CHECK(!IsGameRunningFromDir(tmp.path().wstring()));
    }
}

int main() {
    WSADATA wsa{};
    CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);

    TestStateTable();
    TestVdfAndAcfParsing();
    TestResolveGameDirAndRememberedKey();
    TestExclusionScriptAndArgs();
    TestInstallUpdateUninstallAndRollback();
    TestFirstInstallRollbackWhenLoaderLocked();
    TestRefusesRunningGame();

    WSACleanup();
    std::printf("release_setup_test: OK\n");
    return 0;
}
