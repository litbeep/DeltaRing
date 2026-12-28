#include "installer/Art.h"

#include <objbase.h>
#include <mmsystem.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstring>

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

#ifndef DELTARING_TEST_UPDATE
        // Only from Windows' own folder: a winmm.dll next to Setup is never loaded.
        template <typename Fn>
        Fn FromWinmm(const char* name) noexcept {
            static const HMODULE winmm = LoadLibraryExW(L"winmm.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            return winmm ? reinterpret_cast<Fn>(GetProcAddress(winmm, name)) : nullptr;
        }

        // PlaySound plays one sound at a time, so the buttons have an output of their own:
        // Windows mixes the two, and they are heard over a screen's sound.
        class ButtonOutput {
        public:
            void Play(const BYTE* wave, DWORD size) noexcept {
                if (!open_ || !close_ || !prepare_ || !unprepare_ || !write_ || !reset_)
                    return;
                WAVEFORMATEX format{};
                const BYTE* data = nullptr;
                DWORD data_size = 0;
                if (!Parse(wave, size, format, data, data_size))
                    return;
                Stop();
                if (open_(&device_, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
                    device_ = nullptr;
                    return;
                }
                header_ = {};
                header_.lpData = reinterpret_cast<LPSTR>(const_cast<BYTE*>(data)); // only read
                header_.dwBufferLength = data_size;
                if (prepare_(device_, &header_, sizeof(header_)) == MMSYSERR_NOERROR)
                    write_(device_, &header_, sizeof(header_));
            }

            void Stop() noexcept {
                if (!device_)
                    return;
                reset_(device_);
                unprepare_(device_, &header_, sizeof(header_));
                close_(device_);
                device_ = nullptr;
            }

        private:
            static bool Parse(const BYTE* wave, DWORD size, WAVEFORMATEX& format, const BYTE*& data,
                              DWORD& data_size) noexcept {
                if (size < 12 || memcmp(wave, "RIFF", 4) != 0 || memcmp(wave + 8, "WAVE", 4) != 0)
                    return false;
                bool has_format = false;
                for (DWORD at = 12; size - at >= 8;) {
                    DWORD length = 0;
                    memcpy(&length, wave + at + 4, sizeof(length));
                    const BYTE* chunk = wave + at + 8;
                    if (length > size - at - 8)
                        return false;
                    if (memcmp(wave + at, "fmt ", 4) == 0 && length >= sizeof(PCMWAVEFORMAT)) {
                        memcpy(&format, chunk, sizeof(PCMWAVEFORMAT));
                        has_format = format.wFormatTag == WAVE_FORMAT_PCM;
                    } else if (memcmp(wave + at, "data", 4) == 0) {
                        data = chunk;
                        data_size = length;
                        return has_format;
                    }
                    const DWORD step = 8 + length + (length & 1);
                    if (step > size - at)
                        return false;
                    at += step;
                }
                return false;
            }

            decltype(&waveOutOpen) open_ = FromWinmm<decltype(&waveOutOpen)>("waveOutOpen");
            decltype(&waveOutClose) close_ = FromWinmm<decltype(&waveOutClose)>("waveOutClose");
            decltype(&waveOutPrepareHeader) prepare_ =
                FromWinmm<decltype(&waveOutPrepareHeader)>("waveOutPrepareHeader");
            decltype(&waveOutUnprepareHeader) unprepare_ =
                FromWinmm<decltype(&waveOutUnprepareHeader)>("waveOutUnprepareHeader");
            decltype(&waveOutWrite) write_ = FromWinmm<decltype(&waveOutWrite)>("waveOutWrite");
            decltype(&waveOutReset) reset_ = FromWinmm<decltype(&waveOutReset)>("waveOutReset");
            HWAVEOUT device_ = nullptr;
            WAVEHDR header_{};
        };

        ButtonOutput& Buttons() noexcept {
            static ButtonOutput output;
            return output;
        }

        void PlayScreen(const void* wave, DWORD flags) noexcept {
            static const auto play = FromWinmm<decltype(&PlaySoundW)>("PlaySoundW");
            if (play)
                play(static_cast<LPCWSTR>(wave), nullptr, flags);
        }
#endif
    }

    // Test builds stay silent.
#ifdef DELTARING_TEST_UPDATE
    void PlayScreenSound(SoundId, bool) noexcept {}
    void PlayButtonSound(SoundId) noexcept {}
    void StopSound() noexcept {}
#else
    void PlayScreenSound(SoundId id, bool loop) noexcept {
        DWORD size = 0;
        if (const void* wave = FindBytes(static_cast<int>(id), size))
            PlayScreen(wave, SND_MEMORY | SND_ASYNC | SND_NODEFAULT | (loop ? SND_LOOP : 0));
    }

    void PlayButtonSound(SoundId id) noexcept {
        DWORD size = 0;
        if (const void* wave = FindBytes(static_cast<int>(id), size))
            Buttons().Play(static_cast<const BYTE*>(wave), size);
    }

    void StopSound() noexcept {
        PlayScreen(nullptr, 0);
    }
#endif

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
