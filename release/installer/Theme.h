#pragma once

#include <Windows.h>

// Central visual tokens for DeltaRing Setup.
// A later restyle (e.g. Halo 1 installer theme) should only need to edit
// this header and Window.cpp's paint code.
namespace DeltaRing::Setup::Theme {
    // Window geometry (at 100% / 96 DPI)
    inline constexpr int kWindowWidth = 560;
    inline constexpr int kWindowHeight = 340;
    inline constexpr int kMarginX = 24;
    inline constexpr int kContentWidth = kWindowWidth - kMarginX * 2;

    // Control positions and sizes (at 96 DPI)
    inline constexpr int kTitleY = 20;
    inline constexpr int kTitleH = 38;

    inline constexpr int kInstalledY = 66;
    inline constexpr int kInstalledH = 22;

    inline constexpr int kLatestY = 90;
    inline constexpr int kLatestH = 22;

    inline constexpr int kFolderLabelY = 122;
    inline constexpr int kFolderLabelH = 18;
    inline constexpr int kFolderValueY = 142;
    inline constexpr int kFolderValueH = 24;
    inline constexpr int kChangeFolderW = 120;
    inline constexpr int kChangeFolderH = 26;

    inline constexpr int kStatusY = 182;
    inline constexpr int kStatusH = 38;

    inline constexpr int kProgressY = 226;
    inline constexpr int kProgressH = 14;

    inline constexpr int kPrimaryBtnY = 256;
    inline constexpr int kPrimaryBtnH = 44;
    inline constexpr int kPrimaryBtnW = 220;

    inline constexpr int kExclusionBtnY = 266;
    inline constexpr int kExclusionBtnH = 26;
    inline constexpr int kExclusionBtnW = 210;

    // Palette
    inline constexpr COLORREF kBgColor = RGB(246, 247, 249);
    inline constexpr COLORREF kHeaderBgColor = RGB(255, 255, 255);
    inline constexpr COLORREF kBorderColor = RGB(214, 218, 224);
    inline constexpr COLORREF kTitleTextColor = RGB(24, 30, 38);
    inline constexpr COLORREF kTextColor = RGB(45, 52, 62);
    inline constexpr COLORREF kMutedTextColor = RGB(96, 106, 120);
    inline constexpr COLORREF kErrorTextColor = RGB(176, 42, 55);
    inline constexpr COLORREF kAccentColor = RGB(28, 98, 179);

    // Typography
    inline constexpr wchar_t kFontName[] = L"Segoe UI";
    inline constexpr int kTitleFontPt = 22;
    inline constexpr int kBodyFontPt = 9;
    inline constexpr int kButtonFontPt = 11;
    inline constexpr int kSmallFontPt = 8;

    // Window title
    inline constexpr wchar_t kWindowTitle[] = L"DeltaRing Setup";
    inline constexpr wchar_t kProductHeading[] = L"DeltaRing";

    inline int Scale(int value, UINT dpi) noexcept {
        return MulDiv(value, static_cast<int>(dpi), 96);
    }

    inline int PointToHeight(int pt, UINT dpi) noexcept {
        return -MulDiv(pt, static_cast<int>(dpi), 72);
    }
}
