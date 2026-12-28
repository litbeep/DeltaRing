#pragma once

#include <Windows.h>

// How DeltaRing Setup looks: the 2003 installer of Halo for Windows, with its own pictures and sounds
// (tools/release/import_setup_art.py). Places, fonts and colours are from its LAYOUTFILE, on a 640x480 grid.
namespace DeltaRing::Setup::Theme {
    // Everything in units of 1/96 inch (pixels at 100 %)
    inline constexpr int kWindowWidth = 640;
    inline constexpr int kWindowHeight = 480;

    // Main page: buttons on the left
    inline constexpr int kButtonX = 48;
    inline constexpr int kButtonW = 208;
    inline constexpr int kButtonH = 36;
    inline constexpr int kPrimaryY = 196;
    inline constexpr int kChangeFolderY = 240;
    inline constexpr int kExclusionY = 284;

    // Minimize and close, upper right
    inline constexpr int kSmallButton = 24;
    inline constexpr int kSmallButtonY = 16;
    inline constexpr int kMinimizeX = 576;
    inline constexpr int kCloseX = 600;

    // Main page: text in the framed picture
    inline constexpr RECT kTitleBox{316, 56, 612, 84};
    inline constexpr RECT kInstalledBox{316, 88, 612, 108};
    inline constexpr RECT kLatestBox{316, 108, 612, 128};
    inline constexpr RECT kFolderLabelBox{316, 140, 612, 157};
    inline constexpr RECT kFolderBox{316, 157, 612, 225};
    inline constexpr RECT kStatusBox{316, 316, 612, 404};

    // Page while installing ("FILECOPY")
    inline constexpr RECT kBillboardBox{16, 48, 624, 336};
    inline constexpr RECT kBusyTitleBox{48, 372, 316, 408};
    inline constexpr RECT kBusyStatusBox{336, 347, 540, 370};
    inline constexpr RECT kPercentBox{544, 347, 592, 370};
    inline constexpr RECT kProgressBox{336, 376, 592, 392};

    // Palette
    inline constexpr COLORREF kTextColor = RGB(250, 250, 250);
    inline constexpr COLORREF kLabelColor = RGB(151, 179, 240); // Its highlight colour;
    inline constexpr COLORREF kDisabledTextColor = RGB(128, 128, 128);
    inline constexpr COLORREF kErrorTextColor = RGB(255, 150, 150);
    inline constexpr COLORREF kShadowColor = RGB(0, 0, 0);

    // Typography; sizes in units, as above
    inline constexpr wchar_t kFontName[] = L"Arial";
    inline constexpr int kTitleFont = 22;
    inline constexpr int kButtonFont = 16;
    inline constexpr int kBodyFont = 16;
    inline constexpr int kSmallFont = 14;

    inline constexpr wchar_t kWindowTitle[] = L"DeltaRing Setup";

    inline int Scale(int value, UINT dpi) noexcept {
        return MulDiv(value, static_cast<int>(dpi), 96);
    }

    inline RECT Scale(const RECT& box, UINT dpi) noexcept {
        return {Scale(box.left, dpi), Scale(box.top, dpi), Scale(box.right, dpi), Scale(box.bottom, dpi)};
    }
}
