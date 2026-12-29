#include "WebsocketRace.h"

#include "WebsocketWait.h"
#include "common.h"
#include "hook/Hook.h"
#include "MinHook.h"

#include <offset_mcc.h>

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace MCC::WebsocketRace {
    namespace {
        constexpr std::size_t kThreadOffset = 24; // _Thrd_t inside wspp_websocket_impl
        constexpr std::uint32_t kWaitLimitMs = 1000;

        std::atomic<bool> s_loggedWait{false};
        std::atomic<bool> s_warnedTimeout{false};

        void WaitBeforeClose(void** callback) {
            if (callback == nullptr || *callback == nullptr) {
                return;
            }
            bool waited = false;
            const auto* thread = static_cast<const unsigned char*>(*callback) + kThreadOffset;
            const bool ready = WaitForThreadPublished(thread, kWaitLimitMs, waited);
            if (!waited) {
                return;
            }
            if (ready) {
                if (!s_loggedWait.exchange(true, std::memory_order_relaxed)) {
                    LOG_INFO("MCC: websocket shutdown waited for connect thread to be stored");
                }
            } else if (!s_warnedTimeout.exchange(true, std::memory_order_relaxed)) {
                LOG_WARNING("MCC: websocket shutdown wait timed out; continuing as the game does");
            }
        }

        // Shutdown can run on a threadpool worker before connect_impl stores the std::thread it just started;
        // without waiting, shutdown skips the join and destroying the object later calls std::terminate.
        DefDetourFunction(__int64, __fastcall, Close, void** callback) {
            WaitBeforeClose(callback);
            return ppOriginal_Close(callback);
        }

        DefDetourFunction(__int64, __fastcall, CloseTls, void** callback) {
            WaitBeforeClose(callback);
            return ppOriginal_CloseTls(callback);
        }

        void InstallOne(__int64 base, const AlphaRing::Offset& offset, void* detour, void** original, const char* label) {
            auto* target = reinterpret_cast<void*>(base + offset);
            MH_STATUS status = MH_CreateHook(target, detour, original);
            if (status != MH_OK) {
                LOG_WARNING("MCC: websocket race guard failed to create hook for {} ({})", label, static_cast<int>(status));
                return;
            }
            status = MH_EnableHook(target);
            if (status != MH_OK) {
                LOG_WARNING("MCC: websocket race guard failed to enable hook for {} ({})", label, static_cast<int>(status));
                return;
            }
            LOG_INFO("MCC: websocket race guard installed for {}", label);
        }
    }

    void Initialize() {
        if (AlphaRing::Hook::IsWS()) {
            LOG_INFO("MCC: websocket race guard skipped on Windows Store build");
            return;
        }

        const auto base = reinterpret_cast<__int64>(GetModuleHandleA("MCC-Win64-Shipping.exe"));
        if (base == 0) {
            LOG_WARNING("MCC: websocket race guard skipped; failed to get module base");
            return;
        }

        if (OFFSET_MCC_PF_WEBSOCKET_CLOSE.found()) {
            InstallOne(base, OFFSET_MCC_PF_WEBSOCKET_CLOSE, reinterpret_cast<void*>(&Close),
                       reinterpret_cast<void**>(&ppOriginal_Close), "websocket close");
        } else {
            LOG_WARNING("[Offsets] no websocket close guard: {} isn't in this build", OFFSET_MCC_PF_WEBSOCKET_CLOSE.name);
        }

        if (OFFSET_MCC_PF_WEBSOCKET_CLOSE_TLS.found()) {
            InstallOne(base, OFFSET_MCC_PF_WEBSOCKET_CLOSE_TLS, reinterpret_cast<void*>(&CloseTls),
                       reinterpret_cast<void**>(&ppOriginal_CloseTls), "websocket TLS close");
        } else {
            LOG_WARNING("[Offsets] no websocket TLS close guard: {} isn't in this build",
                        OFFSET_MCC_PF_WEBSOCKET_CLOSE_TLS.name);
        }
    }
}
