#pragma once

#include <Windows.h>

#include <chrono>
#include <cstdint>
#include <thread>

namespace MCC::WebsocketRace {
    // Waits until connect_impl has finished storing the 16-byte _Thrd_t (8-byte handle at +0, uint32 id at +8).
    // +24 inside the websocket object isn't 16-aligned and can cross a cache line, so the id can appear before the
    // handle; both must be nonzero. On MSVC x64 these aligned volatile loads are atomic on the hardware and keep order.
    inline bool WaitForThreadPublished(const void* thread, std::uint32_t limit_ms, bool& waited) {
        const auto* bytes = static_cast<const unsigned char*>(thread);
        const auto* handle = reinterpret_cast<const volatile std::uint64_t*>(bytes);
        const auto* id = reinterpret_cast<const volatile std::uint32_t*>(bytes + 8);

        if (*handle != 0 && *id != 0) {
            waited = false;
            return true;
        }

        waited = true;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(limit_ms);
        for (int yields = 0;; ++yields) {
            if (yields < 64) {
                std::this_thread::yield();
            } else {
                Sleep(1);
            }

            if (*handle != 0 && *id != 0) {
                return true;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                return false;
            }
        }
    }
}
