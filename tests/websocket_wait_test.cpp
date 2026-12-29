// Checks the wait helper that keeps websocket shutdown from racing connect_impl's thread store.
#include "../src/mcc/WebsocketWait.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>

namespace {
    struct alignas(16) FakeThread {
        std::uint64_t handle = 0;
        std::uint32_t id = 0;
        std::uint32_t pad = 0;
    };
}

int main() {
    int failures = 0;

    // Already set: must return true immediately without waiting.
    {
        FakeThread th{0x1234, 42, 0};
        bool waited = true;
        const bool ok = MCC::WebsocketRace::WaitForThreadPublished(&th, 1000, waited);
        if (!ok || waited) {
            std::printf("already set failed: ok=%d waited=%d\n", ok, waited);
            ++failures;
        }
    }

    // Set later by another thread (id first, then handle): must wait and return true.
    {
        FakeThread th{};
        std::atomic<bool> ready{false};
        std::thread writer([&] {
            ready.store(true, std::memory_order_release);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            reinterpret_cast<volatile std::uint32_t*>(&th.id)[0] = 77;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            reinterpret_cast<volatile std::uint64_t*>(&th.handle)[0] = 0x5678;
        });
        while (!ready.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        bool waited = false;
        const bool ok = MCC::WebsocketRace::WaitForThreadPublished(&th, 1000, waited);
        writer.join();
        if (!ok || !waited || th.handle != 0x5678 || th.id != 77) {
            std::printf("delayed publish failed: ok=%d waited=%d handle=%llu id=%u\n", ok, waited,
                        static_cast<unsigned long long>(th.handle), th.id);
            ++failures;
        }
    }

    // Only one of the two there: not published yet, so both must time out.
    for (const FakeThread& half : {FakeThread{0, 42, 0}, FakeThread{0x1234, 0, 0}}) {
        bool waited = false;
        if (MCC::WebsocketRace::WaitForThreadPublished(&half, 30, waited) || !waited) {
            std::printf("half set failed: handle=%llu id=%u waited=%d\n", static_cast<unsigned long long>(half.handle),
                        half.id, waited);
            ++failures;
        }
    }

    // Never set: must time out and return false after about the limit.
    {
        FakeThread th{};
        bool waited = false;
        const auto start = std::chrono::steady_clock::now();
        const bool ok = MCC::WebsocketRace::WaitForThreadPublished(&th, 80, waited);
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        if (ok || !waited || elapsed < 70 || elapsed > 500) {
            std::printf("timeout failed: ok=%d waited=%d elapsed=%lldms\n", ok, waited,
                        static_cast<long long>(elapsed));
            ++failures;
        }
    }

    std::printf(failures ? "websocket wait: %d failures\n" : "websocket wait: all checks passed\n", failures);
    return failures != 0;
}
