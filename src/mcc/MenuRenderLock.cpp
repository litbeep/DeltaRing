#include "MenuRenderLock.h"

#include "common.h"
#include "hook/Hook.h"
#include "MinHook.h"

#include <offset_mcc.h>

#include <atomic>
#include <chrono>
#include <mutex>

namespace MCC::MenuRenderLock {
    namespace {
        // MCC draws its menus and loading screens (Scaleform) through one deferred D3D11 context, which only one thread
        // may use at a time. The UI thread draws into it, a render thread submits it, and any thread that loads a texture
        // fills it through the same context: Scaleform would leave that to its render thread, but MCC never tells it
        // which one that is. That corrupted memory, mostly while a mission loads. Everything that uses the context takes
        // this mutex, and before the texture manager's own, which drawing takes too.
        std::recursive_timed_mutex s_mutex;
        std::atomic<bool> s_warned{false};

        // Waits are a few ms at most. After 2 s something else is wrong, and going on as the unmodified game does beats
        // a frozen game.
        struct Guard {
            bool locked;
            Guard() : locked(s_mutex.try_lock_for(std::chrono::seconds(2))) {
                if (!locked && !s_warned.exchange(true, std::memory_order_relaxed))
                    LOG_WARNING("MCC: menu render lock timed out; continuing without lock");
            }
            ~Guard() {
                if (locked) s_mutex.unlock();
            }
            Guard(const Guard&) = delete;
            Guard& operator=(const Guard&) = delete;
        };

        DefDetourFunction(__int64, __fastcall, Draw, void* renderer, void* root) {
            Guard g;
            return ppOriginal_Draw(renderer, root);
        }

        // Only this and not the render thread's whole frame: that waits for the UI thread to finish drawing.
        DefDetourFunction(__int64, __fastcall, Submit, void* ui) {
            Guard g;
            return ppOriginal_Submit(ui);
        }

        DefDetourFunction(__int64, __fastcall, Setup, void* ui) {
            Guard g;
            return ppOriginal_Setup(ui);
        }

        DefDetourFunction(__int64, __fastcall, Sprite, void* self, void* sheet, float x, float y, void* pixels, float width,
                          float height) {
            Guard g;
            return ppOriginal_Sprite(self, sheet, x, y, pixels, width, height);
        }

        DefDetourFunction(__int64, __fastcall, TextureAdd, char* manager, void* texture, short flags) {
            Guard g;
            return ppOriginal_TextureAdd(manager, texture, flags);
        }

        DefDetourFunction(__int64, __fastcall, TextureAddDepth, char* manager, void* texture) {
            Guard g;
            return ppOriginal_TextureAddDepth(manager, texture);
        }

        DefDetourFunction(void, __fastcall, TextureService, char* manager) {
            Guard g;
            ppOriginal_TextureService(manager);
        }

        DefDetourFunction(char, __fastcall, TextureInit, char* texture) {
            Guard g;
            return ppOriginal_TextureInit(texture);
        }

        DefDetourFunction(char, __fastcall, TextureUpload, char* texture) {
            Guard g;
            return ppOriginal_TextureUpload(texture);
        }

        const AlphaRing::Feature s_offsets{"menu render lock", {
            OFFSET_MCC_PF_UI_DRAW, OFFSET_MCC_PF_UI_SUBMIT, OFFSET_MCC_PF_UI_SETUP, OFFSET_MCC_PF_UI_SPRITE,
            OFFSET_MCC_PF_UI_TEXTURE_ADD, OFFSET_MCC_PF_UI_TEXTURE_ADD_DEPTH, OFFSET_MCC_PF_UI_TEXTURE_SERVICE,
            OFFSET_MCC_PF_UI_TEXTURE_INIT, OFFSET_MCC_PF_UI_TEXTURE_UPLOAD}};

        struct Target {
            const AlphaRing::Offset* offset;
            void* detour;
            void** original;
            void* address;
        };

        // They stay created: a thread may be inside one that was on for a moment.
        void Disable(Target* targets, size_t count) {
            for (size_t i = 0; i < count; ++i) MH_DisableHook(targets[i].address);
        }
    }

    void Initialize() {
        if (AlphaRing::Hook::IsWS()) {
            LOG_INFO("MCC: menu render lock skipped on Windows Store build");
            return;
        }

        if (auto missing = s_offsets.Missing()) { // all or none: a lock some of them don't take is no lock
            LOG_WARNING("[Offsets] no {}: {} isn't in this build", s_offsets.Name(), missing->name);
            return;
        }

        Target targets[] = {
            {&OFFSET_MCC_PF_UI_DRAW, (void*)&Draw, (void**)&ppOriginal_Draw, nullptr},
            {&OFFSET_MCC_PF_UI_SUBMIT, (void*)&Submit, (void**)&ppOriginal_Submit, nullptr},
            {&OFFSET_MCC_PF_UI_SETUP, (void*)&Setup, (void**)&ppOriginal_Setup, nullptr},
            {&OFFSET_MCC_PF_UI_SPRITE, (void*)&Sprite, (void**)&ppOriginal_Sprite, nullptr},
            {&OFFSET_MCC_PF_UI_TEXTURE_ADD, (void*)&TextureAdd, (void**)&ppOriginal_TextureAdd, nullptr},
            {&OFFSET_MCC_PF_UI_TEXTURE_ADD_DEPTH, (void*)&TextureAddDepth, (void**)&ppOriginal_TextureAddDepth, nullptr},
            {&OFFSET_MCC_PF_UI_TEXTURE_SERVICE, (void*)&TextureService, (void**)&ppOriginal_TextureService, nullptr},
            {&OFFSET_MCC_PF_UI_TEXTURE_INIT, (void*)&TextureInit, (void**)&ppOriginal_TextureInit, nullptr},
            {&OFFSET_MCC_PF_UI_TEXTURE_UPLOAD, (void*)&TextureUpload, (void**)&ppOriginal_TextureUpload, nullptr},
        };

        auto base = (__int64)GetModuleHandleA("MCC-Win64-Shipping.exe");
        if (base == 0) {
            LOG_WARNING("MCC: menu render lock skipped; failed to get module base");
            return;
        }

        size_t created = 0;
        for (auto& target : targets) {
            target.address = (void*)(base + *target.offset);
            MH_STATUS status = MH_CreateHook(target.address, target.detour, target.original);
            if (status != MH_OK) {
                LOG_WARNING("MCC: menu render lock failed to create hook for {} ({})", target.offset->name, (int)status);
                Disable(targets, created);
                return;
            }
            ++created;
        }

        for (auto& target : targets) {
            MH_STATUS status = MH_QueueEnableHook(target.address);
            if (status != MH_OK) {
                LOG_WARNING("MCC: menu render lock failed to queue hook for {} ({})", target.offset->name, (int)status);
                Disable(targets, created);
                return;
            }
        }

        MH_STATUS status = MH_ApplyQueued();
        if (status != MH_OK) {
            LOG_WARNING("MCC: menu render lock failed to apply hooks ({})", (int)status);
            Disable(targets, created);
            return;
        }

        LOG_INFO("MCC: menu render lock installed");
    }
}
