#pragma once

#include <Windows.h>

namespace DeltaRing::Setup {
    // Numbers in Art.rc
    inline constexpr int kIconId = 1;
    enum class ArtId : int {
        Autorun = 201,
        FileCopy = 202,
        Complete = 203,
        Billboards = 204,
        Button = 205,
        Close = 206,
        Minimize = 207,
        Progress = 208,
    };
    enum class SoundId : int {
        Opening = 301,
        FileCopy = 302,
        Complete = 303,
        Rollover = 304,
        Click = 305,
    };

    // A screen's sound replaces what is playing; a button's sound never interrupts one.
    // Test builds stay silent.
    void PlayScreenSound(SoundId id, bool loop = false) noexcept;
    void PlayButtonSound(SoundId id) noexcept;
    void StopSound() noexcept;

    // One picture from the exe's resources, scaled to the size it's shown at.
    // 32-bit with premultiplied alpha, ready for GdiAlphaBlend.
    class Picture {
    public:
        Picture() = default;
        ~Picture() { Reset(); }
        Picture(const Picture&) = delete;
        Picture& operator=(const Picture&) = delete;

        // Needs COM. False leaves the picture empty; drawing it then does nothing.
        bool Load(ArtId id, int width, int height) noexcept;
        void Reset() noexcept;

        // Row `row` of `rows` equally high rows, unscaled.
        void Draw(HDC hdc, int x, int y, int row = 0, int rows = 1) const noexcept;

        int width() const noexcept { return width_; }
        int height() const noexcept { return height_; }
        explicit operator bool() const noexcept { return bitmap_ != nullptr; }

    private:
        HBITMAP bitmap_ = nullptr;
        int width_ = 0;
        int height_ = 0;
    };
}
