#include "installer/Window.h"

#include "installer/Art.h"
#include "installer/Exclusion.h"
#include "installer/Game.h"
#include "installer/Install.h"
#include "installer/State.h"
#include "installer/Theme.h"

#include "common/Http.h"
#include "common/Manifest.h"
#include "common/Update.h"
#include "common/Version.h"

#include <Windows.h>
#include <CommCtrl.h>
#include <objbase.h>
#include <objidl.h>
#include <shobjidl.h>

#ifdef DELTARING_TEST_UPDATE
#include <gdiplus.h>
#pragma comment(lib, "gdiplus.lib")
#endif

#include <algorithm>
#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace DeltaRing::Setup {
    namespace {
        constexpr wchar_t kWindowClassName[] = L"DeltaRingSetupWindow";

        constexpr int kCtrlPrimaryBtn = 101;
        constexpr int kCtrlChangeFolderBtn = 102;
        constexpr int kCtrlExclusionBtn = 103;
        constexpr int kCtrlMinimizeBtn = 104;
        constexpr int kCtrlCloseBtn = 105;

        // Rows of a button's picture, as the original's program picks them (row 4 is for the default
        // button while another one has the keyboard)
        constexpr int kButtonRows = 6;
        constexpr int kRowDisabled = 0;
        constexpr int kRowNormal = 1;
        constexpr int kRowHot = 2;
        constexpr int kRowPressed = 3;
        constexpr int kRowDefault = 4;
        constexpr int kRowFocus = 5;

        constexpr int kBillboards = 4;
        constexpr UINT_PTR kBillboardTimer = 1;
        constexpr UINT kBillboardMs = 4000;

        constexpr UINT kMsgCheckDone = WM_APP + 1;
        constexpr UINT kMsgProgress = WM_APP + 2;
        constexpr UINT kMsgOpDone = WM_APP + 3;
        constexpr UINT kMsgAutoShot = WM_APP + 4;

        struct CheckPayload {
            FetchResult fetch;
        };

        struct ProgressPayload {
            int percent = 0;
            std::wstring status;
        };

        struct OpPayload {
            OperationResult result;
            bool was_uninstall = false;
        };

        std::wstring Utf8ToWide(const std::string& s) {
            if (s.empty())
                return {};
            const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
            if (n <= 0)
                return {};
            std::wstring out(static_cast<size_t>(n), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
            return out;
        }

        std::wstring WideVersion(const Version& v) {
            const std::string s = FormatVersion(v);
            return std::wstring(s.begin(), s.end());
        }

        UINT GetDpiForWindowSafe(HWND hwnd) noexcept {
            using Fn = UINT(WINAPI*)(HWND);
            static Fn fn = reinterpret_cast<Fn>(
                GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
            if (fn && hwnd) {
                const UINT dpi = fn(hwnd);
                if (dpi > 0)
                    return dpi;
            }
            HDC hdc = GetDC(hwnd);
            const UINT dpi = hdc ? static_cast<UINT>(GetDeviceCaps(hdc, LOGPIXELSX)) : 96;
            if (hdc)
                ReleaseDC(hwnd, hdc);
            return dpi ? dpi : 96;
        }

#ifdef DELTARING_TEST_UPDATE
        bool SaveBitmapToFile(HBITMAP hbmp, const std::wstring& path) {
            BITMAP bmp{};
            if (!GetObjectW(hbmp, sizeof(bmp), &bmp))
                return false;

            const bool is_png = path.size() >= 4 &&
                                _wcsicmp(path.c_str() + path.size() - 4, L".png") == 0;
            if (is_png) {
                Gdiplus::GdiplusStartupInput input{};
                ULONG_PTR token = 0;
                if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok)
                    return false;
                bool ok = false;
                {
                    Gdiplus::Bitmap bitmap(hbmp, nullptr);
                    UINT num = 0, size = 0;
                    Gdiplus::GetImageEncodersSize(&num, &size);
                    if (size > 0) {
                        std::vector<BYTE> buf(size);
                        auto* encoders = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.data());
                        if (Gdiplus::GetImageEncoders(num, size, encoders) == Gdiplus::Ok) {
                            for (UINT i = 0; i < num; ++i) {
                                if (wcscmp(encoders[i].MimeType, L"image/png") == 0) {
                                    ok = bitmap.Save(path.c_str(), &encoders[i].Clsid, nullptr) ==
                                         Gdiplus::Ok;
                                    break;
                                }
                            }
                        }
                    }
                }
                Gdiplus::GdiplusShutdown(token);
                return ok;
            }

            // Native 32-bit BMP writer
            BITMAPINFOHEADER bi{};
            bi.biSize = sizeof(bi);
            bi.biWidth = bmp.bmWidth;
            bi.biHeight = bmp.bmHeight;
            bi.biPlanes = 1;
            bi.biBitCount = 32;
            bi.biCompression = BI_RGB;

            const DWORD row_bytes = static_cast<DWORD>(bmp.bmWidth) * 4;
            const DWORD img_bytes = row_bytes * static_cast<DWORD>(bmp.bmHeight);
            std::vector<BYTE> pixels(img_bytes);

            HDC hdc = GetDC(nullptr);
            const int copied = GetDIBits(hdc, hbmp, 0, static_cast<UINT>(bmp.bmHeight),
                                         pixels.data(), reinterpret_cast<BITMAPINFO*>(&bi),
                                         DIB_RGB_COLORS);
            ReleaseDC(nullptr, hdc);
            if (copied == 0)
                return false;

            BITMAPFILEHEADER bfh{};
            bfh.bfType = 0x4D42; // "BM"
            bfh.bfOffBits = sizeof(bfh) + sizeof(bi);
            bfh.bfSize = bfh.bfOffBits + img_bytes;

            HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == INVALID_HANDLE_VALUE)
                return false;
            DWORD written = 0;
            bool ok = WriteFile(h, &bfh, sizeof(bfh), &written, nullptr) &&
                      WriteFile(h, &bi, sizeof(bi), &written, nullptr) &&
                      WriteFile(h, pixels.data(), img_bytes, &written, nullptr);
            CloseHandle(h);
            return ok;
        }

        bool CaptureWindowToFile(HWND hwnd, const std::wstring& path) {
            RECT rc{};
            if (!GetWindowRect(hwnd, &rc))
                return false;
            const int w = rc.right - rc.left;
            const int h = rc.bottom - rc.top;
            if (w <= 0 || h <= 0)
                return false;

            HDC wdc = GetWindowDC(hwnd);
            HDC mdc = CreateCompatibleDC(wdc);
            HBITMAP hbmp = CreateCompatibleBitmap(wdc, w, h);
            HGDIOBJ old = SelectObject(mdc, hbmp);

            constexpr UINT kPWRenderFullContent = 2;
            BOOL ok = PrintWindow(hwnd, mdc, kPWRenderFullContent);
            if (!ok)
                ok = PrintWindow(hwnd, mdc, 0);

            SelectObject(mdc, old);
            DeleteDC(mdc);
            ReleaseDC(hwnd, wdc);

            const bool saved = ok && SaveBitmapToFile(hbmp, path);
            DeleteObject(hbmp);
            return saved;
        }
#endif

        class SetupWindow {
        public:
            explicit SetupWindow(const WindowOptions& opts) : options_(opts) {}

            ~SetupWindow() {
                if (worker_.joinable())
                    worker_.join();
                if (check_thread_.joinable())
                    check_thread_.join();
                DestroyFonts();
            }

            bool Create(HINSTANCE instance, int show_cmd) {
                WNDCLASSEXW wc{};
                wc.cbSize = sizeof(wc);
                wc.lpfnWndProc = &SetupWindow::WndProc;
                wc.hInstance = instance;
                wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
                wc.hIcon = static_cast<HICON>(LoadImageW(
                    instance, MAKEINTRESOURCEW(kIconId), IMAGE_ICON,
                    GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_SHARED));
                wc.hIconSm = static_cast<HICON>(LoadImageW(
                    instance, MAKEINTRESOURCEW(kIconId), IMAGE_ICON,
                    GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
                wc.lpszClassName = kWindowClassName;
                wc.hbrBackground = nullptr;
                RegisterClassExW(&wc);

                // Without a title bar Windows doesn't choose a place: the middle of the screen in use.
                POINT cursor{};
                GetCursorPos(&cursor);
                MONITORINFO monitor{};
                monitor.cbSize = sizeof(monitor);
                GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &monitor);
                const RECT work = monitor.rcWork;

                hwnd_ = CreateWindowExW(
                    WS_EX_APPWINDOW, kWindowClassName, Theme::kWindowTitle,
                    WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
                    (work.left + work.right - Theme::kWindowWidth) / 2,
                    (work.top + work.bottom - Theme::kWindowHeight) / 2,
                    Theme::kWindowWidth, Theme::kWindowHeight,
                    nullptr, nullptr, instance, this);
                if (!hwnd_)
                    return false;

                dpi_ = GetDpiForWindowSafe(hwnd_);
#ifdef DELTARING_TEST_UPDATE
                if (!options_.shot_path.empty()) {
                    wchar_t buf[16]{};
                    if (GetEnvironmentVariableW(L"DELTARING_TEST_DPI", buf, 16) > 0 && _wtoi(buf) >= 96)
                        dpi_ = static_cast<UINT>(_wtoi(buf));
                }
#endif
                const int w = Theme::Scale(Theme::kWindowWidth, dpi_);
                const int h = Theme::Scale(Theme::kWindowHeight, dpi_);
                SetWindowPos(hwnd_, nullptr,
                             (std::max)(work.left, (work.left + work.right - w) / 2),
                             (std::max)(work.top, (work.top + work.bottom - h) / 2),
                             w, h, SWP_NOZORDER | SWP_NOACTIVATE);

                CreateFonts(dpi_);
                LoadPictures();
                CreateControls();
                LayoutControls();

                ResolveInitialGame();
                StartCheck();

                ShowWindow(hwnd_, show_cmd);
                UpdateWindow(hwnd_);
                PlayScreenSound(SoundId::Opening);
                return true;
            }

            HWND hwnd() const noexcept { return hwnd_; }

        private:
            static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
                SetupWindow* self = nullptr;
                if (msg == WM_NCCREATE) {
                    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
                    self = static_cast<SetupWindow*>(cs->lpCreateParams);
                    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
                    self->hwnd_ = hwnd;
                } else {
                    self = reinterpret_cast<SetupWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
                }

                if (!self)
                    return DefWindowProcW(hwnd, msg, wp, lp);
                return self->HandleMessage(msg, wp, lp);
            }

            LRESULT HandleMessage(UINT msg, WPARAM wp, LPARAM lp) {
                switch (msg) {
                case WM_PAINT:
                    OnPaint();
                    return 0;

                case WM_ERASEBKGND:
                    return 1;

                case WM_PRINTCLIENT:
                    PaintPage(reinterpret_cast<HDC>(wp));
                    return 0;

                case WM_DRAWITEM:
                    DrawButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
                    return TRUE;

                case WM_NCHITTEST: {
                    // No title bar: the window can be dragged anywhere between its buttons.
                    const LRESULT hit = DefWindowProcW(hwnd_, msg, wp, lp);
                    return hit == HTCLIENT ? HTCAPTION : hit;
                }

                case WM_TIMER:
                    if (wp == kBillboardTimer) {
                        billboard_ = (billboard_ + 1) % kBillboards;
                        const RECT rc = Theme::Scale(Theme::kBillboardBox, dpi_);
                        InvalidateRect(hwnd_, &rc, FALSE);
                    }
                    return 0;

                case WM_ACTIVATE:
                    if (LOWORD(wp) == WA_INACTIVE) {
                        const HWND focus = GetFocus();
                        last_focus_ = focus && IsChild(hwnd_, focus) ? focus : nullptr;
                    }
                    break;

                case WM_SETFOCUS:
                    FocusButton();
                    return 0;

                case WM_COMMAND:
                    if (HIWORD(wp) == BN_CLICKED || HIWORD(wp) == BN_DOUBLECLICKED)
                        OnCommand(LOWORD(wp));
                    return 0;

                case WM_DPICHANGED: {
                    dpi_ = HIWORD(wp);
                    auto* suggested = reinterpret_cast<RECT*>(lp);
                    SetWindowPos(hwnd_, nullptr,
                                 suggested->left, suggested->top,
                                 suggested->right - suggested->left,
                                 suggested->bottom - suggested->top,
                                 SWP_NOZORDER | SWP_NOACTIVATE);
                    DestroyFonts();
                    CreateFonts(dpi_);
                    LoadPictures();
                    LayoutControls();
                    InvalidateAll();
                    return 0;
                }

                case kMsgCheckDone: {
                    std::unique_ptr<CheckPayload> payload(reinterpret_cast<CheckPayload*>(lp));
                    if (check_thread_.joinable())
                        check_thread_.join();
                    checking_ = false;
                    if (payload && payload->fetch.ok) {
                        latest_known_ = true;
                        latest_manifest_ = payload->fetch.manifest;
                        offline_reason_.clear();
                    } else {
                        latest_known_ = false;
                        offline_reason_ = L"Couldn't check for the latest version.";
                        if (payload && !payload->fetch.error.empty()) {
                            offline_reason_ = L"Offline: " + Utf8ToWide(payload->fetch.error);
                        }
                    }
                    RefreshUi();
#ifdef DELTARING_TEST_UPDATE
                    if (!options_.shot_path.empty())
                        PostMessageW(hwnd_, kMsgAutoShot, 0, 0);
#endif
                    return 0;
                }

                case kMsgProgress: {
                    std::unique_ptr<ProgressPayload> payload(reinterpret_cast<ProgressPayload*>(lp));
                    if (payload) {
                        percent_ = std::clamp(payload->percent, 0, 100);
                        status_override_ = payload->status;
                        InvalidateStatusArea();
                    }
                    return 0;
                }

                case kMsgOpDone: {
                    std::unique_ptr<OpPayload> payload(reinterpret_cast<OpPayload*>(lp));
                    if (worker_.joinable())
                        worker_.join();
                    busy_ = false;
                    KillTimer(hwnd_, kBillboardTimer);
                    completed_ = payload && payload->result.ok && !payload->was_uninstall;
                    if (completed_)
                        PlayScreenSound(SoundId::Complete);
                    else
                        StopSound();
                    status_override_.clear();
                    InspectCurrentGame();
                    if (payload && !payload->result.message.empty()) {
                        status_override_ = payload->result.message;
                        status_is_error_ = !payload->result.ok && !payload->result.cancelled;
                    } else {
                        status_is_error_ = false;
                    }
                    RefreshUi();
                    return 0;
                }

#ifdef DELTARING_TEST_UPDATE
                case kMsgAutoShot: {
                    wchar_t page[16]{};
                    if (GetEnvironmentVariableW(L"DELTARING_TEST_PAGE", page, 16) > 0 && wcscmp(page, L"busy") == 0) {
                        busy_ = true;
                        busy_title_ = L"Installing DeltaRing 0.1.0";
                        percent_ = 62;
                        status_override_ = L"Downloading DeltaRing.dll...";
                        RefreshUi();
                    } else if (wcscmp(page, L"complete") == 0) {
                        completed_ = true;
                        InvalidateAll();
                    }
                    for (const uint64_t end = GetTickCount64() + 300; GetTickCount64() < end; Sleep(10)) {
                        MSG msg{};
                        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                            TranslateMessage(&msg);
                            DispatchMessageW(&msg);
                        }
                    }
                    const bool ok = CaptureWindowToFile(hwnd_, options_.shot_path);
                    ExitProcess(ok ? 0 : 2);
                    return 0;
                }
#endif

                case WM_CLOSE:
                    if (swapping_.load()) {
                        status_override_ = L"Finishing file update before closing...";
                        InvalidateStatusArea();
                        return 0;
                    }
                    if (busy_) {
                        status_override_ = L"Please wait for the current operation to finish.";
                        InvalidateStatusArea();
                        return 0;
                    }
                    DestroyWindow(hwnd_);
                    return 0;

                case WM_DESTROY:
                    StopSound();
                    PostQuitMessage(0);
                    return 0;
                }
                return DefWindowProcW(hwnd_, msg, wp, lp);
            }

            void CreateFonts(UINT dpi) {
                const auto make = [dpi](int size, int weight) {
                    return CreateFontW(-Theme::Scale(size, dpi), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                       ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, Theme::kFontName);
                };
                title_font_ = make(Theme::kTitleFont, FW_BOLD);
                button_font_ = make(Theme::kButtonFont, FW_BOLD);
                body_font_ = make(Theme::kBodyFont, FW_NORMAL);
                small_font_ = make(Theme::kSmallFont, FW_NORMAL);
                label_font_ = make(Theme::kSmallFont, FW_BOLD);
            }

            void DestroyFonts() {
                for (HFONT* font : {&title_font_, &button_font_, &body_font_, &small_font_, &label_font_}) {
                    if (*font)
                        DeleteObject(*font);
                    *font = nullptr;
                }
            }

            void LoadPictures() {
                const auto load = [this](Picture& picture, ArtId id, int w, int h) {
                    picture.Load(id, Theme::Scale(w, dpi_), h);
                };
                const int page_h = Theme::Scale(Theme::kWindowHeight, dpi_);
                load(autorun_art_, ArtId::Autorun, Theme::kWindowWidth, page_h);
                load(filecopy_art_, ArtId::FileCopy, Theme::kWindowWidth, page_h);
                load(complete_art_, ArtId::Complete, Theme::kWindowWidth, page_h);
                const RECT& billboard = Theme::kBillboardBox;
                load(billboard_art_, ArtId::Billboards, billboard.right - billboard.left,
                     Theme::Scale(billboard.bottom - billboard.top, dpi_) * kBillboards);
                // Whole rows, so that no state bleeds into the next one
                load(button_art_, ArtId::Button, Theme::kButtonW,
                     Theme::Scale(Theme::kButtonH, dpi_) * kButtonRows);
                const int small_h = Theme::Scale(Theme::kSmallButton, dpi_) * kButtonRows;
                load(close_art_, ArtId::Close, Theme::kSmallButton, small_h);
                load(minimize_art_, ArtId::Minimize, Theme::kSmallButton, small_h);
                load(progress_art_, ArtId::Progress, Theme::kProgressBox.right - Theme::kProgressBox.left,
                     Theme::Scale(Theme::kProgressBox.bottom - Theme::kProgressBox.top, dpi_));
            }

            HWND CreateButton(int id, const wchar_t* text) {
                const HWND button = CreateWindowExW(
                    0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                    0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                    GetModuleHandleW(nullptr), nullptr);
                SetWindowSubclass(button, &SetupWindow::ButtonProc, 1, reinterpret_cast<DWORD_PTR>(this));
                return button;
            }

            void CreateControls() {
                primary_btn_ = CreateButton(kCtrlPrimaryBtn, L"Checking...");
                change_folder_btn_ = CreateButton(kCtrlChangeFolderBtn, L"Change folder...");
                exclusion_btn_ = CreateButton(kCtrlExclusionBtn, L"Security exclusion...");
                minimize_btn_ = CreateButton(kCtrlMinimizeBtn, L"Minimize");
                close_btn_ = CreateButton(kCtrlCloseBtn, L"Close");
            }

            // Lights a button up while the mouse is on it
            static LRESULT CALLBACK ButtonProc(HWND button, UINT msg, WPARAM wp, LPARAM lp,
                                               UINT_PTR id, DWORD_PTR ref) {
                auto* self = reinterpret_cast<SetupWindow*>(ref);
                switch (msg) {
                case WM_MOUSEMOVE:
                    if (self->hot_ != button) {
                        const HWND before = self->hot_;
                        self->hot_ = button;
                        if (before)
                            InvalidateRect(before, nullptr, FALSE);
                        InvalidateRect(button, nullptr, FALSE);
                        PlayButtonSound(SoundId::Rollover);
                        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, button, 0};
                        TrackMouseEvent(&track);
                    }
                    break;
                case WM_MOUSELEAVE:
                    if (self->hot_ == button)
                        self->hot_ = nullptr;
                    InvalidateRect(button, nullptr, FALSE);
                    break;
                case WM_ERASEBKGND:
                    return 1;
                case WM_NCDESTROY:
                    RemoveWindowSubclass(button, &SetupWindow::ButtonProc, id);
                    break;
                }
                return DefSubclassProc(button, msg, wp, lp);
            }

            void LayoutControls() {
                const auto place = [this](HWND button, int x, int y, int w, int h) {
                    MoveWindow(button, Theme::Scale(x, dpi_), Theme::Scale(y, dpi_),
                               Theme::Scale(w, dpi_), Theme::Scale(h, dpi_), TRUE);
                };
                place(primary_btn_, Theme::kButtonX, Theme::kPrimaryY, Theme::kButtonW, Theme::kButtonH);
                place(change_folder_btn_, Theme::kButtonX, Theme::kChangeFolderY, Theme::kButtonW, Theme::kButtonH);
                place(exclusion_btn_, Theme::kButtonX, Theme::kExclusionY, Theme::kButtonW, Theme::kButtonH);
                place(minimize_btn_, Theme::kMinimizeX, Theme::kSmallButtonY, Theme::kSmallButton, Theme::kSmallButton);
                place(close_btn_, Theme::kCloseX, Theme::kSmallButtonY, Theme::kSmallButton, Theme::kSmallButton);
            }

            void SetButton(HWND button, bool visible, bool enabled) {
                if ((!visible || !enabled) && hot_ == button)
                    hot_ = nullptr;
                EnableWindow(button, enabled ? TRUE : FALSE);
                ShowWindow(button, visible ? SW_SHOWNA : SW_HIDE);
            }

            static bool Usable(HWND button) {
                return button && IsWindowEnabled(button) && (GetWindowLongPtrW(button, GWL_STYLE) & WS_VISIBLE);
            }

            // Without a usable button the window itself keeps the keyboard until the main one is ready
            void FocusButton() {
                for (const HWND button : {last_focus_, primary_btn_}) {
                    if (Usable(button)) {
                        last_focus_ = nullptr;
                        SetFocus(button);
                        return;
                    }
                }
            }

            void ResolveInitialGame() {
                if (!options_.game_dir_override.empty()) {
                    game_ = ResolveGameDir(options_.game_dir_override);
                } else {
                    game_ = FindGame();
                }
                InspectCurrentGame();
            }

            void InspectCurrentGame() {
                if (game_.found) {
                    installed_info_ = Inspect(game_.win64_dir);
                } else {
                    installed_info_ = {};
                }
            }

            void StartCheck() {
                if (checking_)
                    return;
                checking_ = true;
                RefreshUi();

                if (check_thread_.joinable())
                    check_thread_.join();

                HWND target = hwnd_;
                check_thread_ = std::thread([target]() {
                    auto* payload = new CheckPayload();
                    HttpOptions opts{};
                    opts.connect_timeout_ms = 5000;
                    opts.receive_timeout_ms = 10000;
                    opts.deadline_ms = 20000;
                    payload->fetch = FetchLatest(opts);
                    PostMessageW(target, kMsgCheckDone, 0, reinterpret_cast<LPARAM>(payload));
                });
            }

            UiState CurrentUiState() const {
                StateInput in{};
                in.game_found = game_.found;
                in.game_is_store = game_.is_microsoft_store;
                in.installed = IsDeltaRingInstalled(installed_info_);
                in.installed_version = installed_info_.version;
                in.checking = checking_;
                in.busy = busy_;
                in.latest_known = latest_known_;
                if (latest_known_) {
                    in.latest_version = latest_manifest_.version;
                    in.loader_matches_manifest = DoesLoaderMatchManifest(game_.win64_dir, latest_manifest_);
                    in.files_ok = installed_info_.mod_present && installed_info_.mod_matches &&
                                  installed_info_.loader_present && installed_info_.loader_ours;
                    in.loader_older = installed_info_.loader_version && *installed_info_.loader_version < in.latest_version;
                }
                in.offline_reason = offline_reason_;
                return ComputeUiState(in);
            }

            void RefreshUi() {
                ui_state_ = CurrentUiState();
                SetWindowTextW(primary_btn_, ui_state_.button_label.c_str());
                const bool is_installed = game_.found && IsDeltaRingInstalled(installed_info_);
                SetButton(primary_btn_, !busy_, ui_state_.button_enabled);
                SetButton(change_folder_btn_, !busy_, !busy_);
                SetButton(exclusion_btn_, !busy_, is_installed && !busy_);
                // The button with the keyboard may just have gone, or the main one just become ready
                const HWND focus = GetFocus();
                if (GetActiveWindow() == hwnd_ && (focus == hwnd_ || !Usable(focus))) {
                    last_focus_ = nullptr;
                    if (focus != hwnd_)
                        SetFocus(hwnd_); // FocusButton follows from WM_SETFOCUS
                    else
                        FocusButton();
                }
                InvalidateAll();
            }

            void InvalidateAll() {
                RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
            }

            void InvalidateStatusArea() {
                if (busy_) {
                    // Status, percentage and bar
                    RECT rc = Theme::Scale(RECT{Theme::kBusyStatusBox.left, Theme::kBusyStatusBox.top,
                                                Theme::kPercentBox.right, Theme::kProgressBox.bottom}, dpi_);
                    InvalidateRect(hwnd_, &rc, FALSE);
                } else {
                    const RECT rc = Theme::Scale(Theme::kStatusBox, dpi_);
                    InvalidateRect(hwnd_, &rc, FALSE);
                }
            }

            // Runs `draw` on a picture of `box` in memory and copies it over in one go
            template <typename Draw>
            static void Buffered(HDC hdc, const RECT& box, Draw draw) {
                const int w = box.right - box.left;
                const int h = box.bottom - box.top;
                if (w <= 0 || h <= 0)
                    return;
                HDC mem = CreateCompatibleDC(hdc);
                HBITMAP bitmap = CreateCompatibleBitmap(hdc, w, h);
                HGDIOBJ old = SelectObject(mem, bitmap);
                SetViewportOrgEx(mem, -box.left, -box.top, nullptr);
                draw(mem);
                BitBlt(hdc, box.left, box.top, w, h, mem, box.left, box.top, SRCCOPY);
                SelectObject(mem, old);
                DeleteObject(bitmap);
                DeleteDC(mem);
            }

            void DrawBackground(HDC hdc) const {
                const RECT all = Theme::Scale(RECT{0, 0, Theme::kWindowWidth, Theme::kWindowHeight}, dpi_);
                FillRect(hdc, &all, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
                (busy_ ? filecopy_art_ : completed_ ? complete_art_ : autorun_art_).Draw(hdc, 0, 0);
            }

            void DrawLabel(HDC hdc, const std::wstring& text, RECT box, HFONT font, COLORREF color,
                           UINT format) const {
                HGDIOBJ old = SelectObject(hdc, font);
                SetBkMode(hdc, TRANSPARENT);
                const int offset = (std::max)(1, Theme::Scale(1, dpi_));
                RECT shadow = box;
                OffsetRect(&shadow, offset, offset);
                SetTextColor(hdc, Theme::kShadowColor);
                DrawTextW(hdc, text.c_str(), -1, &shadow, format | DT_NOPREFIX);
                SetTextColor(hdc, color);
                DrawTextW(hdc, text.c_str(), -1, &box, format | DT_NOPREFIX);
                SelectObject(hdc, old);
            }

            void DrawButton(const DRAWITEMSTRUCT& item) {
                const HWND focus = GetFocus();
                const bool button_has_focus = focus && IsChild(hwnd_, focus);
                const int row = (item.itemState & ODS_DISABLED) ? kRowDisabled
                    : (item.itemState & ODS_SELECTED) ? kRowPressed
                    : hot_ == item.hwndItem ? kRowHot
                    : (item.itemState & ODS_FOCUS) ? kRowFocus
                    : item.CtlID == kCtrlPrimaryBtn && !button_has_focus ? kRowDefault
                    : kRowNormal;
                RECT place = item.rcItem;
                MapWindowPoints(item.hwndItem, hwnd_, reinterpret_cast<POINT*>(&place), 2);

                Buffered(item.hDC, item.rcItem, [&](HDC hdc) {
                    // The page behind it shows at the rounded corners
                    POINT origin{};
                    OffsetViewportOrgEx(hdc, -place.left, -place.top, &origin);
                    DrawBackground(hdc);
                    SetViewportOrgEx(hdc, origin.x, origin.y, nullptr);

                    if (item.CtlID == kCtrlCloseBtn || item.CtlID == kCtrlMinimizeBtn) {
                        (item.CtlID == kCtrlCloseBtn ? close_art_ : minimize_art_).Draw(hdc, 0, 0, row, kButtonRows);
                        return;
                    }
                    button_art_.Draw(hdc, 0, 0, row, kButtonRows);
                    wchar_t text[128]{};
                    GetWindowTextW(item.hwndItem, text, static_cast<int>(std::size(text)));
                    RECT box = item.rcItem;
                    if (row == kRowPressed)
                        OffsetRect(&box, Theme::Scale(1, dpi_), Theme::Scale(1, dpi_));
                    DrawLabel(hdc, text, box, button_font_,
                              row == kRowDisabled ? Theme::kDisabledTextColor : Theme::kTextColor,
                              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                });
            }

            void OnPaint() {
                PAINTSTRUCT ps{};
                HDC hdc = BeginPaint(hwnd_, &ps);
                Buffered(hdc, ps.rcPaint, [this](HDC mem) { PaintPage(mem); });
                EndPaint(hwnd_, &ps);
            }

            void PaintPage(HDC hdc) const {
                DrawBackground(hdc);
                if (busy_)
                    PaintBusy(hdc);
                else
                    PaintMain(hdc);
            }

            void PaintBusy(HDC hdc) const {
                constexpr UINT line = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS;
                const RECT billboard = Theme::Scale(Theme::kBillboardBox, dpi_);
                billboard_art_.Draw(hdc, billboard.left, billboard.top, billboard_, kBillboards);
                DrawLabel(hdc, busy_title_, Theme::Scale(Theme::kBusyTitleBox, dpi_), button_font_,
                          Theme::kTextColor, line);
                DrawLabel(hdc, status_override_.empty() ? ui_state_.status_text : status_override_,
                          Theme::Scale(Theme::kBusyStatusBox, dpi_), small_font_, Theme::kTextColor, line);
                DrawLabel(hdc, std::to_wstring(percent_) + L"%", Theme::Scale(Theme::kPercentBox, dpi_),
                          label_font_, Theme::kTextColor, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

                // The whole bar slides in from the left ("MOVING" in the original's layout)
                const RECT bar = Theme::Scale(Theme::kProgressBox, dpi_);
                const int end = bar.left + MulDiv(bar.right - bar.left, percent_, 100);
                const int saved = SaveDC(hdc);
                IntersectClipRect(hdc, bar.left, bar.top, end, bar.bottom);
                progress_art_.Draw(hdc, end - progress_art_.width(), bar.top);
                RestoreDC(hdc, saved);
            }

            void PaintMain(HDC hdc) const {
                constexpr UINT line = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS;

                std::wstring installed_line;
                if (!game_.found) {
                    installed_line = L"Installed version: \u2014";
                } else if (IsDeltaRingInstalled(installed_info_)) {
                    installed_line = L"Installed version: " +
                        (installed_info_.version ? WideVersion(*installed_info_.version) : L"unknown");
                } else {
                    installed_line = L"Not installed";
                }
                DrawLabel(hdc, L"DeltaRing", Theme::Scale(Theme::kTitleBox, dpi_), title_font_,
                          Theme::kTextColor, line);
                DrawLabel(hdc, installed_line, Theme::Scale(Theme::kInstalledBox, dpi_), button_font_,
                          Theme::kTextColor, line);

                std::wstring latest_line = L"Latest version: ";
                if (checking_)
                    latest_line += L"checking...";
                else if (latest_known_)
                    latest_line += WideVersion(latest_manifest_.version);
                else
                    latest_line += L"unavailable";
                DrawLabel(hdc, latest_line, Theme::Scale(Theme::kLatestBox, dpi_), body_font_,
                          Theme::kTextColor, line);

                DrawLabel(hdc, L"Game folder", Theme::Scale(Theme::kFolderLabelBox, dpi_), label_font_,
                          Theme::kLabelColor, line);
                const std::wstring folder_text = game_.found ? game_.win64_dir
                                                             : (game_.is_microsoft_store
                                                                    ? L"Microsoft Store edition (unsupported)"
                                                                    : L"Not found");
                // EDITCONTROL also breaks names that are wider than the box
                constexpr UINT block = DT_LEFT | DT_TOP | DT_WORDBREAK | DT_EDITCONTROL | DT_END_ELLIPSIS;
                DrawLabel(hdc, folder_text, Theme::Scale(Theme::kFolderBox, dpi_), small_font_,
                          game_.found ? Theme::kTextColor : Theme::kErrorTextColor, block);

                // Standing on the lower edge of its box
                const std::wstring status = status_override_.empty() ? ui_state_.status_text : status_override_;
                RECT box = Theme::Scale(Theme::kStatusBox, dpi_);
                RECT needed{0, 0, box.right - box.left, 0};
                HGDIOBJ old = SelectObject(hdc, body_font_);
                DrawTextW(hdc, status.c_str(), -1, &needed,
                          DT_LEFT | DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX | DT_CALCRECT);
                SelectObject(hdc, old);
                box.top = (std::max)(box.top, box.bottom - needed.bottom);
                DrawLabel(hdc, status, box, body_font_,
                          status_is_error_ ? Theme::kErrorTextColor : Theme::kTextColor, block);
            }

            void OnCommand(int id) {
                if (id >= kCtrlPrimaryBtn && id <= kCtrlCloseBtn)
                    PlayButtonSound(SoundId::Click);
                switch (id) {
                case kCtrlPrimaryBtn:
                    OnPrimaryButton();
                    break;
                case kCtrlChangeFolderBtn:
                    OnChangeFolder();
                    break;
                case kCtrlExclusionBtn:
                    OnExclusionButton();
                    break;
                case kCtrlMinimizeBtn:
                    ShowWindow(hwnd_, SW_MINIMIZE);
                    break;
                case kCtrlCloseBtn:
                case IDCANCEL: // Escape
                    PostMessageW(hwnd_, WM_CLOSE, 0, 0);
                    break;
                case IDOK: { // Enter
                    const HWND focus = GetFocus();
                    const HWND button = focus && IsChild(hwnd_, focus) ? focus : primary_btn_;
                    if (Usable(button))
                        OnCommand(GetDlgCtrlID(button));
                    break;
                }
                }
            }

            void OnChangeFolder() {
                if (busy_)
                    return;

                IFileOpenDialog* dialog = nullptr;
                if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL,
                                            IID_PPV_ARGS(&dialog)))) {
                    return;
                }

                DWORD opts = 0;
                dialog->GetOptions(&opts);
                dialog->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
                dialog->SetTitle(L"Select your Halo: MCC folder");

                if (SUCCEEDED(dialog->Show(hwnd_))) {
                    IShellItem* item = nullptr;
                    if (SUCCEEDED(dialog->GetResult(&item))) {
                        PWSTR path = nullptr;
                        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                            auto resolved = ResolveGameDir(path);
                            CoTaskMemFree(path);
                            if (resolved.found) {
                                game_ = resolved;
                                SaveRememberedGameDir(game_.win64_dir);
                                status_override_.clear();
                                status_is_error_ = false;
                                InspectCurrentGame();
                                RefreshUi();
                            } else {
                                status_override_ = resolved.error;
                                status_is_error_ = true;
                                if (resolved.is_microsoft_store) {
                                    game_ = resolved;
                                    InspectCurrentGame();
                                }
                                RefreshUi();
                            }
                        }
                        item->Release();
                    }
                }
                dialog->Release();
            }

            void OnExclusionButton() {
                if (busy_ || !game_.found)
                    return;
                const auto res = OfferAddExclusion(hwnd_, game_.win64_dir);
                if (!res.message.empty()) {
                    status_override_ = res.message;
                    status_is_error_ = (res.outcome == ExclusionOfferOutcome::Failed);
                    InvalidateStatusArea();
                }
            }

            void OnPrimaryButton() {
                if (busy_ || checking_ || !game_.found)
                    return;

                const UiAction action = ui_state_.action;
                if (action == UiAction::None)
                    return;

                if (action == UiAction::Retry) {
                    status_override_.clear();
                    status_is_error_ = false;
                    StartCheck();
                    return;
                }

                busy_ = true;
                status_is_error_ = false;
                status_override_ = L"Starting...";
                percent_ = 0;
                completed_ = false;
                billboard_ = 0;
                SetTimer(hwnd_, kBillboardTimer, kBillboardMs, nullptr);
                PlayScreenSound(SoundId::FileCopy, true);
                busy_title_ = action == UiAction::Uninstall ? std::wstring(L"Removing DeltaRing")
                    : (action == UiAction::Install ? L"Installing DeltaRing "
                       : action == UiAction::Update ? L"Updating DeltaRing to "
                                                    : L"Repairing DeltaRing ") +
                      WideVersion(latest_manifest_.version);
                RefreshUi();

                if (worker_.joinable())
                    worker_.join();

                HWND target = hwnd_;
                const std::wstring dir = game_.win64_dir;
                const Manifest manifest = latest_manifest_;
                const bool is_first_install = (action == UiAction::Install);

                if (action == UiAction::Uninstall) {
                    worker_ = std::thread([this, target, dir]() {
                        auto* payload = new OpPayload();
                        payload->was_uninstall = true;

                        UninstallCallbacks cb{};
                        cb.on_progress = [target](int pct, const std::wstring& status) {
                            auto* p = new ProgressPayload{pct, status};
                            PostMessageW(target, kMsgProgress, 0, reinterpret_cast<LPARAM>(p));
                        };
                        cb.on_confirm = [target]() -> bool {
#ifdef DELTARING_TEST_UPDATE
                            wchar_t buf[64]{};
                            const DWORD n = GetEnvironmentVariableW(
                                L"DELTARING_TEST_CONFIRM", buf, static_cast<DWORD>(std::size(buf)));
                            if (n > 0)
                                return _wcsicmp(buf, L"yes") == 0 || _wcsicmp(buf, L"1") == 0;
                            return true;
#else
                            const int answer = MessageBoxW(
                                target,
                                L"Remove DeltaRing? Your settings and saves stay.",
                                L"Uninstall DeltaRing",
                                MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
                            return answer == IDYES;
#endif
                        };
                        cb.on_remove_exclusion_offer = [target](const std::wstring& win64_dir) {
                            OfferRemoveExclusion(target, win64_dir);
                        };

                        payload->result = Uninstall(dir, cb);
                        PostMessageW(target, kMsgOpDone, 0, reinterpret_cast<LPARAM>(payload));
                    });
                } else {
                    worker_ = std::thread([this, target, dir, manifest, is_first_install]() {
                        auto* payload = new OpPayload();
                        payload->was_uninstall = false;

                        InstallCallbacks cb{};
                        cb.on_progress = [target](int pct, const std::wstring& status) {
                            auto* p = new ProgressPayload{pct, status};
                            PostMessageW(target, kMsgProgress, 0, reinterpret_cast<LPARAM>(p));
                        };
                        cb.on_first_install_exclusion_offer = [target](const std::wstring& win64_dir) {
                            OfferAddExclusion(target, win64_dir);
                        };
                        cb.on_swap_state = [this](bool swapping) {
                            swapping_.store(swapping);
                        };

                        HttpOptions http_opts{};
                        http_opts.connect_timeout_ms = 5000;
                        http_opts.receive_timeout_ms = 10000;
                        http_opts.deadline_ms = 120000;

                        payload->result = InstallOrUpdate(dir, manifest, is_first_install, cb, http_opts);
                        PostMessageW(target, kMsgOpDone, 0, reinterpret_cast<LPARAM>(payload));
                    });
                }
            }

            WindowOptions options_{};
            HWND hwnd_ = nullptr;
            HWND change_folder_btn_ = nullptr;
            HWND primary_btn_ = nullptr;
            HWND exclusion_btn_ = nullptr;
            HWND minimize_btn_ = nullptr;
            HWND close_btn_ = nullptr;
            HWND hot_ = nullptr;        // Under the mouse
            HWND last_focus_ = nullptr; // Had the keyboard when the window lost it

            UINT dpi_ = 96;
            HFONT title_font_ = nullptr;
            HFONT body_font_ = nullptr;
            HFONT button_font_ = nullptr;
            HFONT small_font_ = nullptr;
            HFONT label_font_ = nullptr;

            Picture autorun_art_;
            Picture filecopy_art_;
            Picture complete_art_;
            Picture billboard_art_;
            Picture button_art_;
            Picture close_art_;
            Picture minimize_art_;
            Picture progress_art_;

            GameLookupResult game_{};
            Installed installed_info_{};
            Manifest latest_manifest_{};
            bool latest_known_ = false;
            bool checking_ = false;
            bool busy_ = false;
            std::atomic<bool> swapping_{false};
            std::wstring offline_reason_;
            std::wstring status_override_;
            bool status_is_error_ = false;
            int percent_ = 0;
            int billboard_ = 0;
            bool completed_ = false; // Installed or updated just now
            std::wstring busy_title_;
            UiState ui_state_{};

            std::thread check_thread_;
            std::thread worker_;
        };
    }

    int RunSetupWindow(HINSTANCE instance, int show_cmd, const WindowOptions& options) {
        INITCOMMONCONTROLSEX icc{};
        icc.dwSize = sizeof(icc);
        icc.dwICC = ICC_STANDARD_CLASSES;
        InitCommonControlsEx(&icc);

        const HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

        SetupWindow window(options);
        if (!window.Create(instance, show_cmd)) {
            if (SUCCEEDED(com_hr))
                CoUninitialize();
            return 1;
        }

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (!IsDialogMessageW(window.hwnd(), &msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }

        if (SUCCEEDED(com_hr))
            CoUninitialize();
        return static_cast<int>(msg.wParam);
    }
}
