#include "installer/Art.h"

#include <objbase.h>
#include <mmsystem.h>
#include <wincodec.h>
#include <wrl/client.h>

namespace DeltaRing::Setup {
    using Microsoft::WRL::ComPtr;

    namespace {
        void* FindBytes(int id, DWORD& size) noexcept {
            const HMODULE module = GetModuleHandleW(nullptr);
            const HRSRC found = FindResourceW(module, MAKEINTRESOURCEW(id), RT_RCDATA);
            const HGLOBAL loaded = found ? LoadResource(module, found) : nullptr;
            size = found ? SizeofResource(module, found) : 0;
            return loaded ? LockResource(loaded) : nullptr;
        }

        void Play(const void* wave, DWORD flags) noexcept {
#ifdef DELTARING_TEST_UPDATE
            (void)wave;
            (void)flags;
#else
            // Only from Windows' own folder: a winmm.dll next to Setup is never loaded.
            using Fn = BOOL(WINAPI*)(LPCWSTR, HMODULE, DWORD);
            static const Fn play = [] {
                const HMODULE winmm = LoadLibraryExW(L"winmm.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
                return winmm ? reinterpret_cast<Fn>(GetProcAddress(winmm, "PlaySoundW")) : nullptr;
            }();
            if (play)
                play(static_cast<LPCWSTR>(wave), nullptr, flags);
#endif
        }

        void PlayResource(SoundId id, DWORD flags) noexcept {
            DWORD size = 0;
            if (const void* wave = FindBytes(static_cast<int>(id), size))
                Play(wave, SND_MEMORY | SND_ASYNC | SND_NODEFAULT | flags);
        }
    }

    void PlayScreenSound(SoundId id, bool loop) noexcept {
        PlayResource(id, loop ? SND_LOOP : 0);
    }

    void PlayButtonSound(SoundId id) noexcept {
        PlayResource(id, SND_NOSTOP);
    }

    void StopSound() noexcept {
        Play(nullptr, 0);
    }

    void Picture::Reset() noexcept {
        if (bitmap_)
            DeleteObject(bitmap_);
        bitmap_ = nullptr;
        width_ = 0;
        height_ = 0;
    }

    bool Picture::Load(ArtId id, int width, int height) noexcept {
        Reset();
        if (width <= 0 || height <= 0)
            return false;

        DWORD size = 0;
        void* bytes = FindBytes(static_cast<int>(id), size);
        if (!bytes || size == 0)
            return false;

        // Windows' own decoder, through COM: no further DLL that could be planted next to Setup.
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> converter;
        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&factory))) ||
            FAILED(factory->CreateStream(&stream)) ||
            FAILED(stream->InitializeFromMemory(static_cast<BYTE*>(bytes), size)) ||
            FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
                                                    &decoder)) ||
            FAILED(decoder->GetFrame(0, &frame)) ||
            FAILED(factory->CreateFormatConverter(&converter)) ||
            FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                                         WICBitmapDitherTypeNone, nullptr, 0.0,
                                         WICBitmapPaletteTypeCustom)) ||
            FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(converter.Get(), static_cast<UINT>(width), static_cast<UINT>(height),
                                      WICBitmapInterpolationModeHighQualityCubic))) {
            return false;
        }

        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* pixels = nullptr;
        HBITMAP bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (!bitmap)
            return false;

        const UINT stride = static_cast<UINT>(width) * 4;
        if (FAILED(scaler->CopyPixels(nullptr, stride, stride * static_cast<UINT>(height),
                                      static_cast<BYTE*>(pixels)))) {
            DeleteObject(bitmap);
            return false;
        }
        bitmap_ = bitmap;
        width_ = width;
        height_ = height;
        return true;
    }

    void Picture::Draw(HDC hdc, int x, int y, int row, int rows) const noexcept {
        if (!bitmap_)
            return;
        const int h = height_ / rows;
        HDC mem = CreateCompatibleDC(hdc);
        HGDIOBJ old = SelectObject(mem, bitmap_);
        constexpr BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        GdiAlphaBlend(hdc, x, y, width_, h, mem, 0, h * row, width_, h, blend);
        SelectObject(mem, old);
        DeleteDC(mem);
    }
}
