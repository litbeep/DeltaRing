#include "../src/bench/NetSim.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#pragma comment(lib, "ws2_32.lib")

#define CHECK(expr)                                                                 \
    do {                                                                            \
        if (!(expr)) {                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);    \
            std::exit(1);                                                           \
        }                                                                           \
    } while (0)

using Clock = std::chrono::steady_clock;

struct Record {
    Clock::time_point at;
    int size = 0;
    uint32_t seq = 0;
};

static std::mutex g_mtx;
static std::condition_variable g_cv;
static std::vector<Record> g_records;

static int WSAAPI FakeSendTo(SOCKET, const char* buf, int len, int, const sockaddr*, int) {
    Record r;
    r.at = Clock::now();
    r.size = len;
    if (len >= static_cast<int>(sizeof(uint32_t))) {
        std::memcpy(&r.seq, buf, sizeof(r.seq));
    }
    {
        std::lock_guard<std::mutex> lock(g_mtx);
        g_records.push_back(r);
    }
    g_cv.notify_all();
    return len;
}

static bool WaitForRecords(size_t want, std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(g_mtx);
    return g_cv.wait_for(lock, timeout, [&] { return g_records.size() >= want; });
}

static void ClearRecords() {
    std::lock_guard<std::mutex> lock(g_mtx);
    g_records.clear();
}

static sockaddr_in MakeAddr() {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(12345);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return addr;
}

static void TestUploadLimit() {
    static AlphaRing::Bench::NetSim::Line line;
    AlphaRing::Bench::NetSim::Settings s;
    s.up = 1000;
    s.buffer = 100;
    line.Set(s);
    CHECK(line.On());

    ClearRecords();
    const sockaddr_in addr = MakeAddr();
    const auto start = Clock::now();
    for (uint32_t i = 0; i < 100; ++i) {
        std::vector<char> data(972, 0);
        std::memcpy(data.data(), &i, sizeof(i));
        line.Queue(&FakeSendTo, INVALID_SOCKET, std::move(data), 0,
                   reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
    }

    CHECK(WaitForRecords(13, std::chrono::milliseconds(1000)));
    // One more gets in for every 8 ms the loop above was held up by other programs.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    std::lock_guard<std::mutex> lock(g_mtx);
    const size_t through = g_records.size();
    CHECK(through >= 13 && through <= 25);
    CHECK(line.counters.delayed == through);
    CHECK(line.counters.full == 100 - through);
    CHECK(line.counters.dropped == 0);

    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(g_records.back().at - start).count();
    CHECK(elapsed_ms >= 100);
    CHECK(elapsed_ms <= 400);

    for (size_t i = 0; i < g_records.size(); ++i) {
        CHECK(g_records[i].size == 972);
        CHECK(g_records[i].seq == static_cast<uint32_t>(i));
    }
}

static void TestNoUploadLimit() {
    static AlphaRing::Bench::NetSim::Line line;
    AlphaRing::Bench::NetSim::Settings s;
    s.delay = 1;
    line.Set(s);
    CHECK(line.On());

    ClearRecords();
    const sockaddr_in addr = MakeAddr();
    for (uint32_t i = 0; i < 100; ++i) {
        std::vector<char> data(972, 0);
        std::memcpy(data.data(), &i, sizeof(i));
        line.Queue(&FakeSendTo, INVALID_SOCKET, std::move(data), 0,
                   reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
    }

    CHECK(WaitForRecords(100, std::chrono::milliseconds(1000)));
    std::lock_guard<std::mutex> lock(g_mtx);
    CHECK(g_records.size() == 100);
    CHECK(line.counters.delayed == 100);
    CHECK(line.counters.full == 0);
    CHECK(line.counters.dropped == 0);
}

int main() {
    TestUploadLimit();
    TestNoUploadLimit();
    std::puts("net_sim_test: PASS");
    return 0;
}
