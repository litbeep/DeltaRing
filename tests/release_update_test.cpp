#include "common/Http.h"
#include "common/Manifest.h"
#include "common/PublicKey.h"
#include "common/Signature.h"
#include "common/Update.h"
#include "release_test_key.h"

#include <WinSock2.h>
#include <WS2tcpip.h>
#include <Windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <random>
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
using namespace DeltaRingTest;

struct RouteResponse {
    int status = 404;
    std::string body;
    bool hang = false;
    bool truncate = false;
    bool trickle = false;
    std::string location;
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

    uint16_t port() const { return port_; }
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

        if (resp.hang) {
            for (int i = 0; i < 40 && !stop_.load(); ++i)
                Sleep(50);
            closesocket(client);
            return;
        }

        if (resp.trickle) {
            std::string hdr = "HTTP/1.1 200 OK\r\nContent-Length: 1000\r\nConnection: close\r\n\r\n";
            send(client, hdr.data(), static_cast<int>(hdr.size()), 0);
            for (int i = 0; i < 40 && !stop_.load(); ++i) {
                char b = 'x';
                if (send(client, &b, 1, 0) <= 0)
                    break;
                Sleep(100);
            }
            closesocket(client);
            return;
        }

        const std::string status_text =
            (resp.status == 200) ? "200 OK" :
            (resp.status == 302) ? "302 Found" :
            (resp.status == 404) ? "404 Not Found" :
            "500 Error";

        std::string hdr = "HTTP/1.1 " + status_text + "\r\n";
        if (!resp.location.empty())
            hdr += "Location: " + resp.location + "\r\n";
        hdr += "Content-Length: " + std::to_string(resp.body.size()) + "\r\n";
        hdr += "Connection: close\r\n\r\n";
        send(client, hdr.data(), static_cast<int>(hdr.size()), 0);

        if (resp.truncate && resp.body.size() > 2) {
            send(client, resp.body.data(), static_cast<int>(resp.body.size() / 2), 0);
        } else if (!resp.body.empty()) {
            send(client, resp.body.data(), static_cast<int>(resp.body.size()), 0);
        }

        closesocket(client);
    }

    std::atomic<bool> stop_{false};
    SOCKET listen_sock_ = INVALID_SOCKET;
    uint16_t port_ = 0;
    std::mutex mtx_;
    std::function<RouteResponse(const std::string&)> handler_;
    std::thread thread_;
};

static std::vector<uint8_t> MakeBytes(std::string_view s) {
    return std::vector<uint8_t>(s.begin(), s.end());
}

static std::string ReadText(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    CHECK(in.is_open());
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

static std::vector<uint8_t> ReadBin(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    CHECK(in.is_open());
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
}

static void WriteBin(const fs::path& p, const std::vector<uint8_t>& data) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    CHECK(out.is_open());
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    out.close();
}

static void ResetDir(const fs::path& dir) {
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    CHECK(!ec);
}

int main() {
    WSADATA wsa{};
    CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);

    const fs::path root = fs::temp_directory_path() /
                          ("deltaring_release_update_test_" + std::to_string(GetCurrentProcessId()));
    ResetDir(root);

    // 1. URL policy checks (production rejects http and embedded userinfo).
    CHECK(IsAllowedProductionUrl(L"https://github.com/litbeep/DeltaRing/releases/latest/download/deltaring.txt"));
    CHECK(IsAllowedProductionUrl(L"https://objects.githubusercontent.com/some/asset"));
    CHECK(!IsAllowedProductionUrl(L"http://github.com/litbeep/DeltaRing/releases/latest/download/deltaring.txt"));
    CHECK(!IsAllowedProductionUrl(L"http://127.0.0.1:8080/deltaring.txt"));
    CHECK(!IsAllowedProductionUrl(L"https://user:pass@github.com/foo"));
    CHECK(!IsAllowedRedirectUrl(L"http://evil.example/DeltaRing.dll", false));
    CHECK(IsAllowedRedirectUrl(L"https://objects.githubusercontent.com/DeltaRing.dll", false));
    CHECK(IsAllowedRedirectUrl(L"http://127.0.0.1:1234/DeltaRing.dll", true));
    CHECK(!IsAllowedRedirectUrl(L"http://evil.example/DeltaRing.dll", true));

    // Production key array rejects test-signed manifest.
    const auto loader_v1 = MakeBytes("loader-v1");
    const auto mod_v1 = MakeBytes("mod-v1-payload-bytes");
    const auto mod_v2 = MakeBytes("mod-v2-payload-bytes-updated");
    const std::string man_v1 = MakeSignedManifestFromBytes("0.1.0", loader_v1, mod_v1);
    const std::string man_v2 = MakeSignedManifestFromBytes("0.2.0", loader_v1, mod_v2);
    {
        Manifest tmp{};
        CHECK(ParseAndVerifyManifest(man_v1, tmp, kProductionPublicKey) == ManifestError::BadSignature);
    }

    LocalHttpServer server;
    CHECK(SetTestBaseUrl(server.base_url()));
    CHECK(!SetTestBaseUrl("http://evil.example:80"));
    CHECK(!SetTestBaseUrl("https://127.0.0.1:80"));
    CHECK(!SetTestBaseUrl("http://127.0.0.1:80/extra"));

    const fs::path game_dir = root / "game";
    ResetDir(game_dir);

    // 2. Good update end-to-end (fetch -> download -> apply -> recover).
    server.SetHandler([&](const std::string& path) -> RouteResponse {
        if (path == "/latest/download/deltaring.txt")
            return {200, man_v1};
        if (path == "/download/v0.1.0/DeltaRing.dll")
            return {200, std::string(mod_v1.begin(), mod_v1.end())};
        return {404, ""};
    });

    HttpOptions fast_opts{};
    fast_opts.connect_timeout_ms = 1000;
    fast_opts.receive_timeout_ms = 1000;
    fast_opts.deadline_ms = 3000;

    auto fetched = FetchLatest(fast_opts);
    CHECK(fetched.ok && fetched.status == FetchStatus::Ok);
    CHECK(CompareWithInstalled(game_dir.wstring(), fetched.manifest) == UpdateDecision::Update);

    auto dl = Download(fetched.manifest, fetched.manifest.mod, fast_opts);
    CHECK(dl.ok && dl.bytes == mod_v1);

    auto applied = ApplyMod(game_dir.wstring(), dl.bytes, fetched.manifest);
    CHECK(applied.ok && applied.status == ApplyStatus::Ok);
    CHECK(ReadBin(game_dir / "DeltaRing.dll") == mod_v1);
    CHECK(ReadText(game_dir / "deltaring.txt") == man_v1);
    CHECK(Recover(game_dir.wstring()));

    // 3. Same version & matching hash -> UpToDate.
    CHECK(CompareWithInstalled(game_dir.wstring(), fetched.manifest) == UpdateDecision::UpToDate);
    Installed info = Inspect(game_dir.wstring());
    CHECK((info.mod_present && info.mod_matches && info.version == Version{0, 1, 0}));

    // 4. Same version with damaged file -> Repair.
    WriteBin(game_dir / "DeltaRing.dll", MakeBytes("corrupted"));
    CHECK(CompareWithInstalled(game_dir.wstring(), fetched.manifest) == UpdateDecision::Repair);
    applied = ApplyMod(game_dir.wstring(), mod_v1, fetched.manifest);
    CHECK(applied.ok);
    CHECK(ReadBin(game_dir / "DeltaRing.dll") == mod_v1);
    CHECK(Recover(game_dir.wstring()));
    CHECK(!fs::exists(game_dir / "DeltaRing.old"));

    // 5. Upgrade v0.1.0 -> v0.2.0.
    server.SetHandler([&](const std::string& path) -> RouteResponse {
        if (path == "/latest/download/deltaring.txt")
            return {200, man_v2};
        if (path == "/download/v0.2.0/DeltaRing.dll")
            return {200, std::string(mod_v2.begin(), mod_v2.end())};
        return {404, ""};
    });
    auto fetched_v2 = FetchLatest(fast_opts);
    CHECK(fetched_v2.ok);
    CHECK(CompareWithInstalled(game_dir.wstring(), fetched_v2.manifest) == UpdateDecision::Update);
    auto dl_v2 = Download(fetched_v2.manifest, fetched_v2.manifest.mod, fast_opts);
    CHECK(dl_v2.ok);
    applied = ApplyMod(game_dir.wstring(), dl_v2.bytes, fetched_v2.manifest);
    CHECK(applied.ok);
    // ApplyMod does not delete .old; Recover does.
    CHECK(fs::exists(game_dir / "DeltaRing.old"));
    CHECK(Recover(game_dir.wstring()));
    CHECK(!fs::exists(game_dir / "DeltaRing.old"));
    CHECK(ReadBin(game_dir / "DeltaRing.dll") == mod_v2);

    // 6. Downgrade refused (v0.1.0 against installed v0.2.0).
    CHECK(CompareWithInstalled(game_dir.wstring(), fetched.manifest) == UpdateDecision::LocalNewer);
    auto downgrade = ApplyMod(game_dir.wstring(), mod_v1, fetched.manifest);
    CHECK(!downgrade.ok && downgrade.status == ApplyStatus::DowngradeRefused);

    // 7. Tampered manifest rejected.
    std::string tampered = man_v2;
    tampered[tampered.find("0.2.0") + 4] = '9';
    server.SetHandler([&](const std::string&) -> RouteResponse { return {200, tampered}; });
    auto bad_man = FetchLatest(fast_opts);
    CHECK(!bad_man.ok && bad_man.status == FetchStatus::BadSignature);

    // 8. Wrong hash rejected on Download.
    server.SetHandler([&](const std::string& path) -> RouteResponse {
        if (path == "/download/v0.2.0/DeltaRing.dll") {
            std::string bad(mod_v2.begin(), mod_v2.end());
            bad[0] ^= 0xFF;
            return {200, bad};
        }
        return {404, ""};
    });
    auto bad_dl = Download(fetched_v2.manifest, fetched_v2.manifest.mod, fast_opts);
    CHECK(!bad_dl.ok);

    // 9. Truncated body rejected.
    server.SetHandler([&](const std::string& path) -> RouteResponse {
        RouteResponse r{};
        r.status = 200;
        r.body = std::string(mod_v2.begin(), mod_v2.end());
        r.truncate = true;
        (void)path;
        return r;
    });
    auto trunc_dl = Download(fetched_v2.manifest, fetched_v2.manifest.mod, fast_opts);
    CHECK(!trunc_dl.ok);

    // 10. 404.
    server.SetHandler([&](const std::string&) -> RouteResponse { return {404, ""}; });
    auto not_found = FetchLatest(fast_opts);
    CHECK(!not_found.ok && not_found.status == FetchStatus::HttpError);

    // 11. Server hangs -> deadline triggers quickly.
    server.SetHandler([&](const std::string&) -> RouteResponse {
        RouteResponse r{};
        r.hang = true;
        return r;
    });
    {
        HttpOptions short_opts{};
        short_opts.connect_timeout_ms = 500;
        short_opts.receive_timeout_ms = 500;
        short_opts.deadline_ms = 600;
        auto t0 = std::chrono::steady_clock::now();
        auto hung = FetchLatest(short_opts);
        auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - t0)
                              .count();
        CHECK(!hung.ok);
        CHECK(elapsed_ms < 2500);
    }

    // 12. Slow trickle -> absolute deadline triggers quickly.
    server.SetHandler([&](const std::string&) -> RouteResponse {
        RouteResponse r{};
        r.trickle = true;
        return r;
    });
    {
        HttpOptions short_opts{};
        short_opts.connect_timeout_ms = 1000;
        short_opts.receive_timeout_ms = 5000; // per-read limit won't fire
        short_opts.deadline_ms = 700;         // absolute deadline must fire
        auto t0 = std::chrono::steady_clock::now();
        auto trickled = HttpGet(server.base_url() + "/trickle", short_opts);
        auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - t0)
                              .count();
        CHECK(!trickled.ok);
        CHECK(elapsed_ms < 2500);
    }

    // 13. Interruption at every step of ApplyMod followed by Recover leaves complete v1 or v2.
    const ApplyStep all_steps[] = {
        ApplyStep::WriteModNew,
        ApplyStep::FlushModNew,
        ApplyStep::VerifyModNew,
        ApplyStep::RenameModToOld,
        ApplyStep::RenameModNewToTarget,
        ApplyStep::WriteManifestNew,
        ApplyStep::FlushManifestNew,
        ApplyStep::VerifyManifestNew,
        ApplyStep::RenameManifestToOld,
        ApplyStep::RenameManifestNewToTarget,
    };

    for (ApplyStep target_step : all_steps) {
        const fs::path step_dir = root / ("step_" + std::to_string(static_cast<int>(target_step)));
        ResetDir(step_dir);
        SetApplyStepHook(nullptr);
        CHECK(ApplyMod(step_dir.wstring(), mod_v1, fetched.manifest).ok);
        CHECK(Recover(step_dir.wstring()));

        SetApplyStepHook([target_step](ApplyStep step, bool after) {
            if (step == target_step && after)
                return false;
            return true;
        });
        auto inter = ApplyMod(step_dir.wstring(), mod_v2, fetched_v2.manifest);
        CHECK(!inter.ok && inter.status == ApplyStatus::Interrupted);
        SetApplyStepHook(nullptr);

        CHECK(Recover(step_dir.wstring()));
        CHECK(fs::exists(step_dir / "DeltaRing.dll"));
        CHECK(!fs::exists(step_dir / "DeltaRing.new"));
        const auto contents = ReadBin(step_dir / "DeltaRing.dll");
        CHECK(contents == mod_v1 || contents == mod_v2);
    }

    // 14. Target file in use (loaded with LoadLibrary using a copy of a small system DLL).
    {
        wchar_t sys_dir[MAX_PATH]{};
        const UINT n = GetSystemDirectoryW(sys_dir, MAX_PATH);
        CHECK(n > 0 && n < MAX_PATH);
        const fs::path src_dll = fs::path(std::wstring(sys_dir, n)) / L"version.dll";
        const fs::path inuse_dir = root / "inuse";
        ResetDir(inuse_dir);
        const fs::path dst_dll = inuse_dir / L"DeltaRing.dll";
        std::error_code ec;
        fs::copy_file(src_dll, dst_dll, fs::copy_options::overwrite_existing, ec);
        CHECK(!ec);

        const auto dll_bytes = ReadBin(dst_dll);
        const std::string dll_man = MakeSignedManifestFromBytes("1.0.0", loader_v1, dll_bytes);
        Manifest parsed_dll_man{};
        CHECK(ParseAndVerifyManifest(dll_man, parsed_dll_man) == ManifestError::Ok);

        HMODULE loaded = LoadLibraryW(dst_dll.c_str());
        CHECK(loaded != nullptr);
        auto res = ApplyMod(inuse_dir.wstring(), dll_bytes, parsed_dll_man);
        CHECK(res.ok);
        FreeLibrary(loaded);
        CHECK(Recover(inuse_dir.wstring()));
        CHECK(!fs::exists(inuse_dir / "DeltaRing.old"));
        CHECK(ReadBin(dst_dll) == dll_bytes);
    }

    // 15. Two threads competing for UpdateLock (non-blocking) and FilesLock.
    {
        const fs::path lock_dir = root / "locks";
        ResetDir(lock_dir);
        UpdateLock lock1(lock_dir.wstring());
        CHECK(lock1.acquired());
        std::atomic<bool> second_acquired{true};
        std::thread t([&]() {
            UpdateLock lock2(lock_dir.wstring());
            second_acquired.store(lock2.acquired());
        });
        t.join();
        CHECK(!second_acquired.load());

        std::atomic<int> counter{0};
        std::thread t1([&]() {
            FilesLock fl(lock_dir.wstring(), 2000);
            CHECK(fl.acquired());
            counter.fetch_add(1);
            Sleep(50);
        });
        std::thread t2([&]() {
            FilesLock fl(lock_dir.wstring(), 2000);
            CHECK(fl.acquired());
            counter.fetch_add(1);
            Sleep(50);
        });
        t1.join();
        t2.join();
        CHECK(counter.load() == 2);
    }

    // 16. Cancel stress test: cancel from another thread during connect, headers, and body
    // 200 times with random 0-30 ms delays, no crash, no handle growth, under 15 s.
    {
        struct CancelServer {
            SOCKET listen_sock = INVALID_SOCKET;
            uint16_t port = 0;
            std::atomic<bool> stop{false};
            std::atomic<int> active{0};
            std::thread accept_thread;

            CancelServer() {
                listen_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                CHECK(listen_sock != INVALID_SOCKET);
                sockaddr_in addr{};
                addr.sin_family = AF_INET;
                addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                addr.sin_port = 0;
                CHECK(bind(listen_sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
                CHECK(listen(listen_sock, 64) == 0);
                int len = sizeof(addr);
                CHECK(getsockname(listen_sock, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
                port = ntohs(addr.sin_port);

                accept_thread = std::thread([this]() {
                    while (!stop.load(std::memory_order_acquire)) {
                        SOCKET c = accept(listen_sock, nullptr, nullptr);
                        if (c == INVALID_SOCKET)
                            break;
                        active.fetch_add(1, std::memory_order_acq_rel);
                        std::thread([this, c]() {
                            DWORD tv = 50;
                            setsockopt(c, SOL_SOCKET, SO_RCVTIMEO,
                                       reinterpret_cast<const char*>(&tv), sizeof(tv));
                            char buf[4096]{};
                            const int n = recv(c, buf, sizeof(buf) - 1, 0);
                            if (n > 0) {
                                std::string req(buf, static_cast<size_t>(n));
                                if (req.find("GET /headers") == 0) {
                                    // Hold connection open without sending headers until client closes.
                                    char probe = 0;
                                    while (!stop.load(std::memory_order_acquire)) {
                                        const int r = recv(c, &probe, 1, 0);
                                        if (r == 0)
                                            break;
                                        if (r < 0 && WSAGetLastError() != WSAETIMEDOUT)
                                            break;
                                    }
                                } else if (req.find("GET /body") == 0) {
                                    // Send headers, then trickle body slowly until client closes.
                                    const char* hdr =
                                        "HTTP/1.1 200 OK\r\n"
                                        "Content-Length: 100000\r\n"
                                        "Connection: close\r\n\r\n";
                                    if (send(c, hdr, static_cast<int>(std::strlen(hdr)), 0) > 0) {
                                        char chunk[16];
                                        std::memset(chunk, 'z', sizeof(chunk));
                                        while (!stop.load(std::memory_order_acquire)) {
                                            if (send(c, chunk, sizeof(chunk), 0) <= 0)
                                                break;
                                            Sleep(10);
                                        }
                                    }
                                }
                            }
                            closesocket(c);
                            active.fetch_sub(1, std::memory_order_acq_rel);
                        }).detach();
                    }
                });
            }

            void WaitIdle(DWORD timeout_ms = 2000) const {
                const uint64_t end = GetTickCount64() + timeout_ms;
                while (active.load(std::memory_order_acquire) > 0 && GetTickCount64() < end)
                    Sleep(5);
            }

            ~CancelServer() {
                stop.store(true, std::memory_order_release);
                if (listen_sock != INVALID_SOCKET) {
                    closesocket(listen_sock);
                    listen_sock = INVALID_SOCKET;
                }
                if (accept_thread.joinable())
                    accept_thread.join();
                WaitIdle(3000);
            }
        } cancel_srv;

        // Warm up WinHTTP before snapshotting handle count.
        {
            const std::string warm_url = "http://127.0.0.1:" + std::to_string(cancel_srv.port) + "/connect";
            HttpOptions warm_opts{};
            warm_opts.connect_timeout_ms = 500;
            warm_opts.receive_timeout_ms = 500;
            warm_opts.deadline_ms = 1000;
            (void)HttpGet(warm_url, warm_opts);
            cancel_srv.WaitIdle();
        }

        DWORD handles_before = 0;
        CHECK(GetProcessHandleCount(GetCurrentProcess(), &handles_before));

        std::mt19937 rng(42);
        std::uniform_int_distribution<int> delay_dist(0, 30);
        const auto t0 = std::chrono::steady_clock::now();

        for (int i = 0; i < 200; ++i) {
            const int phase = i % 3;
            const std::string path = (phase == 0) ? "/connect"
                                   : (phase == 1) ? "/headers"
                                                  : "/body";
            const std::string url = "http://127.0.0.1:" + std::to_string(cancel_srv.port) + path;

            std::atomic<bool> cancel{false};
            HttpOptions opts{};
            opts.connect_timeout_ms = 2000;
            opts.receive_timeout_ms = 2000;
            opts.deadline_ms = 5000;
            opts.cancel = &cancel;

            const int delay_ms = delay_dist(rng);
            std::thread canceller([&cancel, delay_ms]() {
                if (delay_ms > 0)
                    Sleep(static_cast<DWORD>(delay_ms));
                cancel.store(true, std::memory_order_release);
            });

            (void)HttpGet(url, opts);
            canceller.join();
        }

        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - t0)
                                    .count();
        cancel_srv.WaitIdle(3000);

        DWORD handles_after = 0;
        CHECK(GetProcessHandleCount(GetCurrentProcess(), &handles_after));
        std::printf("cancel stress: %lld ms, handles %lu -> %lu (active=%d)\n",
                    static_cast<long long>(elapsed_ms),
                    static_cast<unsigned long>(handles_before),
                    static_cast<unsigned long>(handles_after),
                    cancel_srv.active.load());
        if (handles_after > handles_before + 16) {
            Sleep(500);
            DWORD handles_later = 0;
            GetProcessHandleCount(GetCurrentProcess(), &handles_later);
            std::printf("cancel stress after 500ms: handles %lu (active=%d)\n",
                        static_cast<unsigned long>(handles_later),
                        cancel_srv.active.load());
        }
        CHECK(elapsed_ms < 15000);
        CHECK(handles_after <= handles_before + 16);
    }

    ClearTestBaseUrl();
    std::error_code ec;
    fs::remove_all(root, ec);
    WSACleanup();
    std::puts("release_update_test: PASS");
    return 0;
}
