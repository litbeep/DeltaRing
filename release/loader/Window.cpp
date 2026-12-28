#include "loader/Window.h"

#include <Windows.h>
#include <CommCtrl.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <new>
#include <string>

namespace DeltaRing::Loader {
    namespace {
        // Single place for visual styling so the loader UI can be restyled later.
        struct Theme {
            COLORREF background = RGB(245, 245, 247);
            COLORREF text = RGB(24, 24, 28);
            COLORREF muted_text = RGB(96, 96, 108);
            COLORREF progress_fill = RGB(45, 118, 210);
            COLORREF progress_track = RGB(218, 222, 228);
            const wchar_t* font_family = L"Segoe UI";
            int font_size_pt = 9;
            int width_px = 400;
            int height_px = 148;
            int notice_width_px = 440;
            int notice_height_px = 172;
            int margin_px = 18;
            int button_w_px = 92;
            int button_h_px = 30;
            int bar_h_px = 18;
        };

        const Theme kTheme{};

        constexpr wchar_t kProgressClassName[] = L"DeltaRingUpdateWindow";
        constexpr wchar_t kNoticeClassName[] = L"DeltaRingNoticeWindow";
        constexpr UINT kMsgUpdateProgress = WM_APP + 1;
        constexpr UINT kMsgCloseWindow = WM_APP + 2;
        constexpr int kCtrlSkipButton = 1001;
        constexpr int kCtrlOkButton = 1002;
        constexpr UINT_PTR kTimerAutoClose = 1;
        constexpr UINT kNoticeAutoCloseMs = 15000;

        bool IsBenchMode() noexcept {
            wchar_t buf[8]{};
            return GetEnvironmentVariableW(L"DR_BENCH_PORT", buf, 8) > 0;
        }

        void EnableThreadPerMonitorDpi() noexcept {
            using FnSetThreadDpi = DPI_AWARENESS_CONTEXT(WINAPI*)(DPI_AWARENESS_CONTEXT);
            HMODULE user32 = GetModuleHandleW(L"user32.dll");
            if (!user32)
                return;
            auto fn = reinterpret_cast<FnSetThreadDpi>(
                GetProcAddress(user32, "SetThreadDpiAwarenessContext"));
            if (fn)
                fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        }

        UINT GetWindowDpiSafe(HWND hwnd) noexcept {
            using FnGetDpiForWindow = UINT(WINAPI*)(HWND);
            HMODULE user32 = GetModuleHandleW(L"user32.dll");
            if (user32) {
                auto fn = reinterpret_cast<FnGetDpiForWindow>(
                    GetProcAddress(user32, "GetDpiForWindow"));
                if (fn && hwnd) {
                    const UINT dpi = fn(hwnd);
                    if (dpi > 0)
                        return dpi;
                }
            }
            HDC dc = GetDC(hwnd);
            UINT dpi = dc ? static_cast<UINT>(GetDeviceCaps(dc, LOGPIXELSY)) : 96;
            if (dc)
                ReleaseDC(hwnd, dc);
            return dpi > 0 ? dpi : 96;
        }

        int Scale(int px, UINT dpi) noexcept {
            return MulDiv(px, static_cast<int>(dpi), 96);
        }

        HFONT CreateUiFont(UINT dpi) noexcept {
            return CreateFontW(-MulDiv(kTheme.font_size_pt, static_cast<int>(dpi), 72),
                               0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS,
                               kTheme.font_family);
        }

        void CenterOnWorkArea(HWND hwnd, int win_w, int win_h) noexcept {
            RECT work{};
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
            const int x = work.left + ((work.right - work.left) - win_w) / 2;
            const int y = work.top + ((work.bottom - work.top) - win_h) / 2;
            SetWindowPos(hwnd, HWND_TOPMOST, x, y, win_w, win_h, SWP_SHOWWINDOW);
        }

        struct ProgressState {
            std::wstring title_text;
            std::shared_ptr<std::atomic<bool>> cancel;
            std::atomic<uint64_t> received{0};
            std::atomic<uint64_t> total{0};
            std::atomic<bool> close_requested{false};
            std::atomic<HWND> hwnd{nullptr};
            HWND btn_skip = nullptr;
            HFONT font = nullptr;
            HBRUSH bg_brush = nullptr;
            UINT dpi = 96;
            HANDLE ready_event = nullptr;

            ~ProgressState() noexcept {
                if (ready_event) {
                    CloseHandle(ready_event);
                    ready_event = nullptr;
                }
            }
        };

        void LayoutProgressControls(ProgressState* s, HWND hwnd) noexcept {
            if (!s)
                return;
            RECT rc{};
            GetClientRect(hwnd, &rc);
            const int margin = Scale(kTheme.margin_px, s->dpi);
            const int btn_w = Scale(kTheme.button_w_px, s->dpi);
            const int btn_h = Scale(kTheme.button_h_px, s->dpi);
            if (s->btn_skip) {
                SetWindowPos(s->btn_skip, nullptr,
                             rc.right - margin - btn_w,
                             rc.bottom - margin - btn_h,
                             btn_w, btn_h, SWP_NOZORDER);
                if (s->font)
                    SendMessageW(s->btn_skip, WM_SETFONT, reinterpret_cast<WPARAM>(s->font), TRUE);
            }
        }

        void PaintProgress(ProgressState* s, HWND hwnd) noexcept {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            if (!hdc || !s) {
                EndPaint(hwnd, &ps);
                return;
            }

            RECT rc{};
            GetClientRect(hwnd, &rc);
            FillRect(hdc, &rc, s->bg_brush);

            const int margin = Scale(kTheme.margin_px, s->dpi);
            const int bar_h = Scale(kTheme.bar_h_px, s->dpi);
            const int text_h = Scale(24, s->dpi);
            const int bar_top = margin + text_h + Scale(10, s->dpi);

            HFONT old_font = s->font ? static_cast<HFONT>(SelectObject(hdc, s->font)) : nullptr;
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, kTheme.text);

            RECT title_rc{margin, margin, rc.right - margin, margin + text_h};
            DrawTextW(hdc, s->title_text.c_str(), static_cast<int>(s->title_text.size()),
                      &title_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

            const uint64_t received = s->received.load(std::memory_order_relaxed);
            const uint64_t total = s->total.load(std::memory_order_relaxed);
            int percent = 0;
            if (total > 0) {
                percent = static_cast<int>((std::min<uint64_t>)(100, (received * 100) / total));
            }

            RECT track_rc{margin, bar_top, rc.right - margin, bar_top + bar_h};
            HBRUSH track_brush = CreateSolidBrush(kTheme.progress_track);
            FillRect(hdc, &track_rc, track_brush);
            DeleteObject(track_brush);

            if (percent > 0) {
                const int fill_w = MulDiv(track_rc.right - track_rc.left, percent, 100);
                RECT fill_rc{track_rc.left, track_rc.top, track_rc.left + fill_w, track_rc.bottom};
                HBRUSH fill_brush = CreateSolidBrush(kTheme.progress_fill);
                FillRect(hdc, &fill_rc, fill_brush);
                DeleteObject(fill_brush);
            }

            wchar_t pct_buf[32]{};
            std::swprintf(pct_buf, 32, L"%d%%", percent);
            SetTextColor(hdc, kTheme.muted_text);
            const int btn_h = Scale(kTheme.button_h_px, s->dpi);
            RECT pct_rc{margin, rc.bottom - margin - btn_h,
                        rc.right - margin - Scale(kTheme.button_w_px, s->dpi) - Scale(12, s->dpi),
                        rc.bottom - margin};
            DrawTextW(hdc, pct_buf, -1, &pct_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

            if (old_font)
                SelectObject(hdc, old_font);
            EndPaint(hwnd, &ps);
        }

        void TriggerSkip(ProgressState* s, HWND hwnd) noexcept {
            if (s && s->cancel)
                s->cancel->store(true, std::memory_order_release);
            ShowWindow(hwnd, SW_HIDE);
        }

        LRESULT CALLBACK ProgressWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) noexcept {
            auto* s = reinterpret_cast<ProgressState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            switch (msg) {
            case WM_CREATE: {
                auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
                s = static_cast<ProgressState*>(cs->lpCreateParams);
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(s));
                if (s) {
                    s->dpi = GetWindowDpiSafe(hwnd);
                    s->font = CreateUiFont(s->dpi);
                    s->bg_brush = CreateSolidBrush(kTheme.background);
                    s->btn_skip = CreateWindowExW(
                        0, L"BUTTON", L"Skip",
                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                        0, 0, 10, 10, hwnd,
                        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kCtrlSkipButton)),
                        cs->hInstance, nullptr);
                    LayoutProgressControls(s, hwnd);
                }
                return 0;
            }
            case WM_DPICHANGED: {
                if (s) {
                    s->dpi = HIWORD(wParam);
                    if (s->font)
                        DeleteObject(s->font);
                    s->font = CreateUiFont(s->dpi);
                    auto* suggested = reinterpret_cast<RECT*>(lParam);
                    SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                                 suggested->right - suggested->left,
                                 suggested->bottom - suggested->top,
                                 SWP_NOZORDER | SWP_NOACTIVATE);
                    LayoutProgressControls(s, hwnd);
                    InvalidateRect(hwnd, nullptr, TRUE);
                }
                return 0;
            }
            case WM_SIZE:
                LayoutProgressControls(s, hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            case WM_PAINT:
                PaintProgress(s, hwnd);
                return 0;
            case WM_ERASEBKGND:
                return 1;
            case WM_COMMAND:
                if (LOWORD(wParam) == kCtrlSkipButton) {
                    TriggerSkip(s, hwnd);
                    return 0;
                }
                break;
            case WM_KEYDOWN:
                if (wParam == VK_ESCAPE) {
                    TriggerSkip(s, hwnd);
                    return 0;
                }
                break;
            case WM_CLOSE:
                TriggerSkip(s, hwnd);
                return 0;
            case kMsgUpdateProgress:
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            case kMsgCloseWindow:
                DestroyWindow(hwnd);
                return 0;
            case WM_DESTROY:
                if (s) {
                    if (s->font) {
                        DeleteObject(s->font);
                        s->font = nullptr;
                    }
                    if (s->bg_brush) {
                        DeleteObject(s->bg_brush);
                        s->bg_brush = nullptr;
                    }
                }
                PostQuitMessage(0);
                return 0;
            default:
                break;
            }
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }

        DWORD WINAPI ProgressThreadProc(LPVOID param) noexcept {
            std::unique_ptr<std::shared_ptr<ProgressState>> holder(
                static_cast<std::shared_ptr<ProgressState>*>(param));
            std::shared_ptr<ProgressState> state = holder ? std::move(*holder) : nullptr;
            holder.reset();
            if (!state)
                return 0;

            ProgressState* s = state.get();

            EnableThreadPerMonitorDpi();

            HINSTANCE inst = GetModuleHandleW(nullptr);
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = ProgressWndProc;
            wc.hInstance = inst;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hbrBackground = nullptr;
            wc.lpszClassName = kProgressClassName;
            RegisterClassExW(&wc);

            HWND hwnd = CreateWindowExW(
                WS_EX_TOPMOST | WS_EX_APPWINDOW,
                kProgressClassName,
                L"DeltaRing",
                WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                CW_USEDEFAULT, CW_USEDEFAULT, kTheme.width_px, kTheme.height_px,
                nullptr, nullptr, inst, s);
            s->hwnd.store(hwnd, std::memory_order_release);
            if (s->ready_event)
                SetEvent(s->ready_event);

            if (!hwnd)
                return 0;

            const UINT dpi = GetWindowDpiSafe(hwnd);
            RECT desired{0, 0, Scale(kTheme.width_px, dpi), Scale(kTheme.height_px, dpi)};
            AdjustWindowRectEx(&desired, GetWindowLongW(hwnd, GWL_STYLE), FALSE,
                               GetWindowLongW(hwnd, GWL_EXSTYLE));
            CenterOnWorkArea(hwnd, desired.right - desired.left, desired.bottom - desired.top);
            SetForegroundWindow(hwnd);
            UpdateWindow(hwnd);

            if (s->close_requested.load(std::memory_order_acquire)) {
                DestroyWindow(hwnd);
            }

            MSG msg{};
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
                    TriggerSkip(s, hwnd);
                    continue;
                }
                if (!IsDialogMessageW(hwnd, &msg)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }

            s->hwnd.store(nullptr, std::memory_order_release);
            return 0;
        }

        struct NoticeState {
            std::wstring text;
            HWND btn_ok = nullptr;
            HFONT font = nullptr;
            HBRUSH bg_brush = nullptr;
            UINT dpi = 96;
        };

        void LayoutNoticeControls(NoticeState* s, HWND hwnd) noexcept {
            if (!s)
                return;
            RECT rc{};
            GetClientRect(hwnd, &rc);
            const int margin = Scale(kTheme.margin_px, s->dpi);
            const int btn_w = Scale(kTheme.button_w_px, s->dpi);
            const int btn_h = Scale(kTheme.button_h_px, s->dpi);
            if (s->btn_ok) {
                SetWindowPos(s->btn_ok, nullptr,
                             rc.right - margin - btn_w,
                             rc.bottom - margin - btn_h,
                             btn_w, btn_h, SWP_NOZORDER);
                if (s->font)
                    SendMessageW(s->btn_ok, WM_SETFONT, reinterpret_cast<WPARAM>(s->font), TRUE);
            }
        }

        LRESULT CALLBACK NoticeWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) noexcept {
            auto* s = reinterpret_cast<NoticeState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            switch (msg) {
            case WM_CREATE: {
                auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
                s = static_cast<NoticeState*>(cs->lpCreateParams);
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(s));
                if (s) {
                    s->dpi = GetWindowDpiSafe(hwnd);
                    s->font = CreateUiFont(s->dpi);
                    s->bg_brush = CreateSolidBrush(kTheme.background);
                    s->btn_ok = CreateWindowExW(
                        0, L"BUTTON", L"OK",
                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                        0, 0, 10, 10, hwnd,
                        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kCtrlOkButton)),
                        cs->hInstance, nullptr);
                    LayoutNoticeControls(s, hwnd);
                }
                SetTimer(hwnd, kTimerAutoClose, kNoticeAutoCloseMs, nullptr);
                return 0;
            }
            case WM_TIMER:
                if (wParam == kTimerAutoClose) {
                    DestroyWindow(hwnd);
                    return 0;
                }
                break;
            case WM_PAINT: {
                PAINTSTRUCT ps{};
                HDC hdc = BeginPaint(hwnd, &ps);
                if (hdc && s) {
                    RECT rc{};
                    GetClientRect(hwnd, &rc);
                    FillRect(hdc, &rc, s->bg_brush);
                    const int margin = Scale(kTheme.margin_px, s->dpi);
                    const int btn_h = Scale(kTheme.button_h_px, s->dpi);
                    HFONT old_font = s->font ? static_cast<HFONT>(SelectObject(hdc, s->font)) : nullptr;
                    SetBkMode(hdc, TRANSPARENT);
                    SetTextColor(hdc, kTheme.text);
                    RECT text_rc{margin, margin, rc.right - margin, rc.bottom - margin - btn_h - Scale(12, s->dpi)};
                    DrawTextW(hdc, s->text.c_str(), static_cast<int>(s->text.size()),
                              &text_rc, DT_LEFT | DT_TOP | DT_WORDBREAK);
                    if (old_font)
                        SelectObject(hdc, old_font);
                }
                EndPaint(hwnd, &ps);
                return 0;
            }
            case WM_ERASEBKGND:
                return 1;
            case WM_COMMAND:
                if (LOWORD(wParam) == kCtrlOkButton) {
                    DestroyWindow(hwnd);
                    return 0;
                }
                break;
            case WM_KEYDOWN:
                if (wParam == VK_ESCAPE || wParam == VK_RETURN) {
                    DestroyWindow(hwnd);
                    return 0;
                }
                break;
            case WM_CLOSE:
                DestroyWindow(hwnd);
                return 0;
            case WM_DESTROY:
                KillTimer(hwnd, kTimerAutoClose);
                if (s) {
                    if (s->font) {
                        DeleteObject(s->font);
                        s->font = nullptr;
                    }
                    if (s->bg_brush) {
                        DeleteObject(s->bg_brush);
                        s->bg_brush = nullptr;
                    }
                }
                PostQuitMessage(0);
                return 0;
            default:
                break;
            }
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }

        DWORD WINAPI NoticeThreadProc(LPVOID param) noexcept {
            std::unique_ptr<std::shared_ptr<NoticeState>> holder(
                static_cast<std::shared_ptr<NoticeState>*>(param));
            std::shared_ptr<NoticeState> state = holder ? std::move(*holder) : nullptr;
            holder.reset();
            if (!state)
                return 0;

            NoticeState* s = state.get();

            EnableThreadPerMonitorDpi();

            HINSTANCE inst = GetModuleHandleW(nullptr);
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = NoticeWndProc;
            wc.hInstance = inst;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.lpszClassName = kNoticeClassName;
            RegisterClassExW(&wc);

            HWND hwnd = CreateWindowExW(
                WS_EX_TOPMOST | WS_EX_APPWINDOW,
                kNoticeClassName,
                L"DeltaRing",
                WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                CW_USEDEFAULT, CW_USEDEFAULT, kTheme.notice_width_px, kTheme.notice_height_px,
                nullptr, nullptr, inst, s);
            if (!hwnd)
                return 0;

            const UINT dpi = GetWindowDpiSafe(hwnd);
            RECT desired{0, 0, Scale(kTheme.notice_width_px, dpi), Scale(kTheme.notice_height_px, dpi)};
            AdjustWindowRectEx(&desired, GetWindowLongW(hwnd, GWL_STYLE), FALSE,
                               GetWindowLongW(hwnd, GWL_EXSTYLE));
            CenterOnWorkArea(hwnd, desired.right - desired.left, desired.bottom - desired.top);
            SetForegroundWindow(hwnd);
            UpdateWindow(hwnd);

            MSG msg{};
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                if (msg.message == WM_KEYDOWN && (msg.wParam == VK_ESCAPE || msg.wParam == VK_RETURN)) {
                    DestroyWindow(hwnd);
                    continue;
                }
                if (!IsDialogMessageW(hwnd, &msg)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }
            return 0;
        }
    }

    struct ProgressWindow::Impl {
        std::shared_ptr<ProgressState> state;
        HANDLE thread = nullptr;
    };

    ProgressWindow::~ProgressWindow() noexcept {
        Close();
    }

    void ProgressWindow::Open(const std::wstring& version,
                              std::shared_ptr<std::atomic<bool>> cancel) noexcept {
        try {
            if (IsBenchMode())
                return;
            Close();

            auto state = std::make_shared<ProgressState>();
            state->title_text = L"Updating DeltaRing to " + version;
            state->cancel = std::move(cancel);
            state->ready_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);

            auto* impl = new (std::nothrow) Impl();
            if (!impl)
                return;
            impl->state = state;

            auto* param = new (std::nothrow) std::shared_ptr<ProgressState>(state);
            if (!param) {
                delete impl;
                return;
            }

            HANDLE thread = CreateThread(nullptr, 0, ProgressThreadProc, param, 0, nullptr);
            if (!thread) {
                delete param;
                delete impl;
                return;
            }

            impl->thread = thread;
            impl_ = impl;

            if (state->ready_event)
                WaitForSingleObject(state->ready_event, 2000);
        } catch (...) {
        }
    }

    void ProgressWindow::SetProgress(uint64_t received, uint64_t total) noexcept {
        if (!impl_ || !impl_->state)
            return;
        impl_->state->received.store(received, std::memory_order_relaxed);
        impl_->state->total.store(total, std::memory_order_relaxed);
        HWND hwnd = impl_->state->hwnd.load(std::memory_order_acquire);
        if (hwnd)
            PostMessageW(hwnd, kMsgUpdateProgress, 0, 0);
    }

    void ProgressWindow::Close() noexcept {
        Impl* impl = impl_;
        impl_ = nullptr;
        if (!impl)
            return;

        if (impl->state) {
            impl->state->close_requested.store(true, std::memory_order_release);
            HWND hwnd = impl->state->hwnd.load(std::memory_order_acquire);
            if (hwnd)
                PostMessageW(hwnd, kMsgCloseWindow, 0, 0);
        }

        if (impl->thread) {
            WaitForSingleObject(impl->thread, 3000);
            CloseHandle(impl->thread);
            impl->thread = nullptr;
        }
        delete impl;
    }

    void ShowMissingModNotice(const std::wstring& reason) noexcept {
        try {
            if (IsBenchMode())
                return;

            auto state = std::make_shared<NoticeState>();
            state->text = L"DeltaRing could not be loaded.\n\n";
            if (!reason.empty()) {
                state->text += reason;
                state->text += L"\n\n";
            }
            state->text += L"Run DeltaRing Setup to repair the installation. "
                           L"The game will continue without DeltaRing.\n"
                           L"(This message closes automatically after 15 seconds.)";

            auto* param = new (std::nothrow) std::shared_ptr<NoticeState>(state);
            if (!param)
                return;

            HANDLE thread = CreateThread(nullptr, 0, NoticeThreadProc, param, 0, nullptr);
            if (!thread) {
                delete param;
                return;
            }
            WaitForSingleObject(thread, kNoticeAutoCloseMs + 3000);
            CloseHandle(thread);
        } catch (...) {
        }
    }
}
