#include "installer/Window.h"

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
        constexpr int kCtrlProgress = 104;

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
                if (bg_brush_)
                    DeleteObject(bg_brush_);
                if (header_brush_)
                    DeleteObject(header_brush_);
            }

            bool Create(HINSTANCE instance, int show_cmd) {
                WNDCLASSEXW wc{};
                wc.cbSize = sizeof(wc);
                wc.lpfnWndProc = &SetupWindow::WndProc;
                wc.hInstance = instance;
                wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
                wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
                wc.lpszClassName = kWindowClassName;
                wc.hbrBackground = nullptr;
                RegisterClassExW(&wc);

                dpi_ = 96;
                RECT rc{0, 0, Theme::kWindowWidth, Theme::kWindowHeight};
                constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
                AdjustWindowRect(&rc, style, FALSE);

                hwnd_ = CreateWindowExW(
                    0, kWindowClassName, Theme::kWindowTitle, style,
                    CW_USEDEFAULT, CW_USEDEFAULT,
                    rc.right - rc.left, rc.bottom - rc.top,
                    nullptr, nullptr, instance, this);
                if (!hwnd_)
                    return false;

                const UINT actual_dpi = GetDpiForWindowSafe(hwnd_);
                if (actual_dpi != dpi_) {
                    dpi_ = actual_dpi;
                    ApplyDpiWindowSize(dpi_);
                }

                CreateFonts(dpi_);
                CreateControls();
                LayoutControls();

                bg_brush_ = CreateSolidBrush(Theme::kBgColor);
                header_brush_ = CreateSolidBrush(Theme::kHeaderBgColor);

                ResolveInitialGame();
                StartCheck();

                ShowWindow(hwnd_, show_cmd);
                UpdateWindow(hwnd_);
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

                case WM_COMMAND:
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
                    ApplyControlFonts();
                    LayoutControls();
                    InvalidateRect(hwnd_, nullptr, TRUE);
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
                        SendMessageW(progress_, PBM_SETPOS, static_cast<WPARAM>(payload->percent), 0);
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
                    status_override_.clear();
                    InspectCurrentGame();
                    if (payload && !payload->result.message.empty()) {
                        status_override_ = payload->result.message;
                        status_is_error_ = !payload->result.ok && !payload->result.cancelled;
                    } else {
                        status_is_error_ = false;
                    }
                    SendMessageW(progress_, PBM_SETPOS, payload && payload->result.ok ? 100 : 0, 0);
                    RefreshUi();
                    return 0;
                }

#ifdef DELTARING_TEST_UPDATE
                case kMsgAutoShot: {
                    // Windows fades a button from disabled to enabled; wait until it's done.
                    for (const uint64_t end = GetTickCount64() + 800; GetTickCount64() < end; Sleep(10)) {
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
                    PostQuitMessage(0);
                    return 0;
                }
                return DefWindowProcW(hwnd_, msg, wp, lp);
            }

            void ApplyDpiWindowSize(UINT dpi) {
                RECT rc{0, 0, Theme::Scale(Theme::kWindowWidth, dpi),
                        Theme::Scale(Theme::kWindowHeight, dpi)};
                const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE));
                AdjustWindowRect(&rc, style, FALSE);
                SetWindowPos(hwnd_, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
                             SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            }

            void CreateFonts(UINT dpi) {
                title_font_ = CreateFontW(Theme::PointToHeight(Theme::kTitleFontPt, dpi), 0, 0, 0,
                                          FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                          DEFAULT_PITCH | FF_SWISS, Theme::kFontName);
                body_font_ = CreateFontW(Theme::PointToHeight(Theme::kBodyFontPt, dpi), 0, 0, 0,
                                         FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                         OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                         DEFAULT_PITCH | FF_SWISS, Theme::kFontName);
                button_font_ = CreateFontW(Theme::PointToHeight(Theme::kButtonFontPt, dpi), 0, 0, 0,
                                           FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                           DEFAULT_PITCH | FF_SWISS, Theme::kFontName);
                small_font_ = CreateFontW(Theme::PointToHeight(Theme::kSmallFontPt, dpi), 0, 0, 0,
                                          FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                          DEFAULT_PITCH | FF_SWISS, Theme::kFontName);
            }

            void DestroyFonts() {
                if (title_font_) { DeleteObject(title_font_); title_font_ = nullptr; }
                if (body_font_) { DeleteObject(body_font_); body_font_ = nullptr; }
                if (button_font_) { DeleteObject(button_font_); button_font_ = nullptr; }
                if (small_font_) { DeleteObject(small_font_); small_font_ = nullptr; }
            }

            void CreateControls() {
                const HINSTANCE inst = GetModuleHandleW(nullptr);
                change_folder_btn_ = CreateWindowExW(
                    0, L"BUTTON", L"Change folder...",
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                    0, 0, 100, 24, hwnd_,
                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kCtrlChangeFolderBtn)), inst, nullptr);

                progress_ = CreateWindowExW(
                    0, PROGRESS_CLASSW, nullptr,
                    WS_CHILD | WS_VISIBLE | PBS_SMOOTH,
                    0, 0, 100, 14, hwnd_,
                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kCtrlProgress)), inst, nullptr);
                SendMessageW(progress_, PBM_SETRANGE, 0, MAKELPARAM(0, 100));

                primary_btn_ = CreateWindowExW(
                    0, L"BUTTON", L"Checking...",
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                    0, 0, 200, 40, hwnd_,
                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kCtrlPrimaryBtn)), inst, nullptr);

                exclusion_btn_ = CreateWindowExW(
                    0, L"BUTTON", L"Windows Security exclusion...",
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                    0, 0, 200, 24, hwnd_,
                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kCtrlExclusionBtn)), inst, nullptr);

                ApplyControlFonts();
            }

            void ApplyControlFonts() {
                if (change_folder_btn_)
                    SendMessageW(change_folder_btn_, WM_SETFONT, reinterpret_cast<WPARAM>(small_font_), TRUE);
                if (primary_btn_)
                    SendMessageW(primary_btn_, WM_SETFONT, reinterpret_cast<WPARAM>(button_font_), TRUE);
                if (exclusion_btn_)
                    SendMessageW(exclusion_btn_, WM_SETFONT, reinterpret_cast<WPARAM>(small_font_), TRUE);
            }

            void LayoutControls() {
                const int mx = Theme::Scale(Theme::kMarginX, dpi_);
                const int cw = Theme::Scale(Theme::kContentWidth, dpi_);

                const int cf_w = Theme::Scale(Theme::kChangeFolderW, dpi_);
                const int cf_h = Theme::Scale(Theme::kChangeFolderH, dpi_);
                MoveWindow(change_folder_btn_, mx + cw - cf_w,
                           Theme::Scale(Theme::kFolderValueY - 2, dpi_), cf_w, cf_h, TRUE);

                MoveWindow(progress_, mx, Theme::Scale(Theme::kProgressY, dpi_),
                           cw, Theme::Scale(Theme::kProgressH, dpi_), TRUE);

                const int pb_w = Theme::Scale(Theme::kPrimaryBtnW, dpi_);
                const int pb_h = Theme::Scale(Theme::kPrimaryBtnH, dpi_);
                MoveWindow(primary_btn_, mx, Theme::Scale(Theme::kPrimaryBtnY, dpi_), pb_w, pb_h, TRUE);

                const int ex_w = Theme::Scale(Theme::kExclusionBtnW, dpi_);
                const int ex_h = Theme::Scale(Theme::kExclusionBtnH, dpi_);
                MoveWindow(exclusion_btn_, mx + cw - ex_w,
                           Theme::Scale(Theme::kExclusionBtnY, dpi_), ex_w, ex_h, TRUE);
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
                }
                in.offline_reason = offline_reason_;
                return ComputeUiState(in);
            }

            void RefreshUi() {
                ui_state_ = CurrentUiState();
                SetWindowTextW(primary_btn_, ui_state_.button_label.c_str());
                EnableWindow(primary_btn_, ui_state_.button_enabled ? TRUE : FALSE);
                EnableWindow(change_folder_btn_, busy_ ? FALSE : TRUE);
                const bool is_installed = game_.found && IsDeltaRingInstalled(installed_info_);
                EnableWindow(exclusion_btn_, (is_installed && !busy_) ? TRUE : FALSE);
                InvalidateRect(hwnd_, nullptr, TRUE);
            }

            void InvalidateStatusArea() {
                RECT rc{
                    0, Theme::Scale(Theme::kStatusY - 4, dpi_),
                    Theme::Scale(Theme::kWindowWidth, dpi_),
                    Theme::Scale(Theme::kProgressY - 2, dpi_)
                };
                InvalidateRect(hwnd_, &rc, TRUE);
            }

            void OnPaint() {
                PAINTSTRUCT ps{};
                HDC hdc = BeginPaint(hwnd_, &ps);

                RECT client{};
                GetClientRect(hwnd_, &client);

                // Background
                FillRect(hdc, &client, bg_brush_);

                // Header band
                RECT header{0, 0, client.right, Theme::Scale(Theme::kTitleY + Theme::kTitleH + 54, dpi_)};
                FillRect(hdc, &header, header_brush_);

                HPEN pen = CreatePen(PS_SOLID, 1, Theme::kBorderColor);
                HGDIOBJ old_pen = SelectObject(hdc, pen);
                MoveToEx(hdc, 0, header.bottom, nullptr);
                LineTo(hdc, client.right, header.bottom);
                SelectObject(hdc, old_pen);
                DeleteObject(pen);

                SetBkMode(hdc, TRANSPARENT);
                const int mx = Theme::Scale(Theme::kMarginX, dpi_);
                const int cw = Theme::Scale(Theme::kContentWidth, dpi_);

                // Heading
                HGDIOBJ old_font = SelectObject(hdc, title_font_);
                SetTextColor(hdc, Theme::kTitleTextColor);
                RECT title_rc{mx, Theme::Scale(Theme::kTitleY, dpi_),
                              mx + cw, Theme::Scale(Theme::kTitleY + Theme::kTitleH, dpi_)};
                DrawTextW(hdc, Theme::kProductHeading, -1, &title_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

                // Version lines
                SelectObject(hdc, body_font_);
                SetTextColor(hdc, Theme::kTextColor);

                std::wstring installed_line;
                if (!game_.found) {
                    installed_line = L"Installed version: \u2014";
                } else if (IsDeltaRingInstalled(installed_info_)) {
                    if (installed_info_.version)
                        installed_line = L"Installed version: " + WideVersion(*installed_info_.version);
                    else
                        installed_line = L"Installed version: unknown";
                } else {
                    installed_line = L"Not installed";
                }
                RECT inst_rc{mx, Theme::Scale(Theme::kInstalledY, dpi_),
                             mx + cw, Theme::Scale(Theme::kInstalledY + Theme::kInstalledH, dpi_)};
                DrawTextW(hdc, installed_line.c_str(), -1, &inst_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

                std::wstring latest_line;
                if (checking_) {
                    latest_line = L"Latest version: checking...";
                } else if (latest_known_) {
                    latest_line = L"Latest version: " + WideVersion(latest_manifest_.version);
                } else {
                    latest_line = L"Latest version: unavailable";
                }
                SetTextColor(hdc, Theme::kMutedTextColor);
                RECT lat_rc{mx, Theme::Scale(Theme::kLatestY, dpi_),
                            mx + cw, Theme::Scale(Theme::kLatestY + Theme::kLatestH, dpi_)};
                DrawTextW(hdc, latest_line.c_str(), -1, &lat_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

                // Folder section
                SelectObject(hdc, small_font_);
                SetTextColor(hdc, Theme::kMutedTextColor);
                RECT fl_rc{mx, Theme::Scale(Theme::kFolderLabelY, dpi_),
                           mx + cw, Theme::Scale(Theme::kFolderLabelY + Theme::kFolderLabelH, dpi_)};
                DrawTextW(hdc, L"Game folder:", -1, &fl_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

                SelectObject(hdc, body_font_);
                SetTextColor(hdc, game_.found ? Theme::kTextColor : Theme::kErrorTextColor);
                const int cf_reserve = Theme::Scale(Theme::kChangeFolderW + 12, dpi_);
                const std::wstring folder_text = game_.found ? game_.win64_dir
                                                             : (game_.is_microsoft_store
                                                                    ? L"Microsoft Store edition (unsupported)"
                                                                    : L"Not found");
                RECT fv_rc{mx, Theme::Scale(Theme::kFolderValueY, dpi_),
                           mx + cw - cf_reserve,
                           Theme::Scale(Theme::kFolderValueY + Theme::kFolderValueH, dpi_)};
                DrawTextW(hdc, folder_text.c_str(), -1, &fv_rc,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_PATH_ELLIPSIS | DT_NOPREFIX);

                // Status text
                const std::wstring status = status_override_.empty() ? ui_state_.status_text : status_override_;
                SetTextColor(hdc, status_is_error_ ? Theme::kErrorTextColor : Theme::kTextColor);
                RECT st_rc{mx, Theme::Scale(Theme::kStatusY, dpi_),
                           mx + cw, Theme::Scale(Theme::kStatusY + Theme::kStatusH, dpi_)};
                DrawTextW(hdc, status.c_str(), -1, &st_rc, DT_LEFT | DT_TOP | DT_WORDBREAK);

                SelectObject(hdc, old_font);
                EndPaint(hwnd_, &ps);
            }

            void OnCommand(int id) {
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
                SendMessageW(progress_, PBM_SETPOS, 0, 0);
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
            HWND progress_ = nullptr;
            HWND primary_btn_ = nullptr;
            HWND exclusion_btn_ = nullptr;

            UINT dpi_ = 96;
            HFONT title_font_ = nullptr;
            HFONT body_font_ = nullptr;
            HFONT button_font_ = nullptr;
            HFONT small_font_ = nullptr;
            HBRUSH bg_brush_ = nullptr;
            HBRUSH header_brush_ = nullptr;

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
            UiState ui_state_{};

            std::thread check_thread_;
            std::thread worker_;
        };
    }

    int RunSetupWindow(HINSTANCE instance, int show_cmd, const WindowOptions& options) {
        INITCOMMONCONTROLSEX icc{};
        icc.dwSize = sizeof(icc);
        icc.dwICC = ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES;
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
