#include "../src/log/KeepLogs.h"

#include <Windows.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#define CHECK(expr)                                                                 \
    do {                                                                            \
        if (!(expr)) {                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);    \
            std::exit(1);                                                           \
        }                                                                           \
    } while (0)

namespace fs = std::filesystem;

static void WriteFile(const fs::path& p, const std::string& content) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    CHECK(out.is_open());
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.close();
}

static std::string ReadFile(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    CHECK(in.is_open());
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

int main() {
    const fs::path dir = fs::temp_directory_path() / ("delta_ring_keep_logs_test_" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    CHECK(!ec);

    const fs::path log = dir / "alpha_ring_info.log";
    auto slot = [&](int n) { return dir / ("alpha_ring_info." + std::to_string(n) + ".log"); };

    // No file: nothing happens.
    AlphaRing::Log::KeepOldLog(log.string(), 5);
    CHECK(!fs::exists(log));
    CHECK(!fs::exists(slot(0)));
    CHECK(!fs::exists(slot(1)));

    // One start: .1 has the content, original is gone.
    WriteFile(log, "start1");
    AlphaRing::Log::KeepOldLog(log.string(), 5);
    CHECK(!fs::exists(log));
    CHECK(!fs::exists(slot(0)));
    CHECK(fs::exists(slot(1)));
    CHECK(ReadFile(slot(1)) == "start1");

    // Seven starts total with keep=5: .1 is newest ("start7"), .5 oldest kept ("start3"), no .6, no .0.
    for (int i = 2; i <= 7; ++i) {
        WriteFile(log, "start" + std::to_string(i));
        AlphaRing::Log::KeepOldLog(log.string(), 5);
    }
    CHECK(!fs::exists(log));
    CHECK(!fs::exists(slot(0)));
    CHECK(!fs::exists(slot(6)));
    for (int i = 1; i <= 5; ++i) {
        CHECK(fs::exists(slot(i)));
        CHECK(ReadFile(slot(i)) == "start" + std::to_string(8 - i));
    }

    // Empty file: nothing shifts.
    WriteFile(log, "");
    AlphaRing::Log::KeepOldLog(log.string(), 5);
    CHECK(fs::exists(log));
    CHECK(fs::file_size(log) == 0);
    CHECK(ReadFile(slot(1)) == "start7");
    CHECK(ReadFile(slot(5)) == "start3");

    // File held open without FILE_SHARE_DELETE: nothing shifts, nothing lost.
    WriteFile(log, "locked");
    HANDLE handle = CreateFileA(log.string().c_str(), GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(handle != INVALID_HANDLE_VALUE);
    AlphaRing::Log::KeepOldLog(log.string(), 5);
    CloseHandle(handle);

    CHECK(fs::exists(log));
    CHECK(ReadFile(log) == "locked");
    CHECK(!fs::exists(slot(0)));
    CHECK(!fs::exists(slot(6)));
    CHECK(ReadFile(slot(1)) == "start7");
    CHECK(ReadFile(slot(5)) == "start3");

    fs::remove_all(dir, ec);
    std::puts("keep_logs_test: PASS");
    return 0;
}
