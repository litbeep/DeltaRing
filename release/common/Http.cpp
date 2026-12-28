#include "common/Http.h"

#include <Windows.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <new>
#include <string>
#include <vector>

namespace DeltaRing {
    namespace {
#ifdef DELTARING_TEST_UPDATE
        std::mutex g_test_url_mutex;
        std::string g_test_base_url;

        bool IsValidTestBaseUrl(std::string_view url) noexcept {
            constexpr std::string_view kPrefix = "http://127.0.0.1:";
            if (url.substr(0, kPrefix.size()) != kPrefix)
                return false;
            const std::string_view port_str = url.substr(kPrefix.size());
            if (port_str.empty() || port_str.size() > 5)
                return false;
            uint32_t port = 0;
            for (char c : port_str) {
                if (c < '0' || c > '9')
                    return false;
                port = port * 10u + static_cast<uint32_t>(c - '0');
            }
            return port >= 1u && port <= 65535u;
        }
#endif

        std::wstring Utf8ToWide(std::string_view text) {
            if (text.empty())
                return {};
            const int len = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                                static_cast<int>(text.size()), nullptr, 0);
            if (len <= 0)
                return {};
            std::wstring out(static_cast<size_t>(len), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                out.data(), len);
            return out;
        }

        struct ParsedUrl {
            INTERNET_SCHEME scheme = 0;
            std::wstring host;
            INTERNET_PORT port = 0;
            std::wstring path_and_query;
            bool has_userinfo = false;
        };

        bool CrackUrl(std::wstring_view url, ParsedUrl& out) noexcept {
            out = {};
            if (url.empty() || url.size() > 4096)
                return false;
            try {
                std::wstring copy(url);
                URL_COMPONENTS uc{};
                uc.dwStructSize = sizeof(uc);
                uc.dwSchemeLength = static_cast<DWORD>(-1);
                uc.dwHostNameLength = static_cast<DWORD>(-1);
                uc.dwUserNameLength = static_cast<DWORD>(-1);
                uc.dwPasswordLength = static_cast<DWORD>(-1);
                uc.dwUrlPathLength = static_cast<DWORD>(-1);
                uc.dwExtraInfoLength = static_cast<DWORD>(-1);

                if (!WinHttpCrackUrl(copy.c_str(), static_cast<DWORD>(copy.size()), 0, &uc))
                    return false;

                out.scheme = uc.nScheme;
                out.port = uc.nPort;
                out.has_userinfo = (uc.dwUserNameLength > 0 || uc.dwPasswordLength > 0);
                if (uc.lpszHostName && uc.dwHostNameLength > 0)
                    out.host.assign(uc.lpszHostName, uc.dwHostNameLength);
                if (uc.lpszUrlPath && uc.dwUrlPathLength > 0)
                    out.path_and_query.assign(uc.lpszUrlPath, uc.dwUrlPathLength);
                else
                    out.path_and_query = L"/";
                if (uc.lpszExtraInfo && uc.dwExtraInfoLength > 0)
                    out.path_and_query.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
                return !out.host.empty();
            } catch (...) {
                out = {};
                return false;
            }
        }

        bool IsAllowedSchemeAndHost(const ParsedUrl& parsed, bool allow_test_http) noexcept {
            if (parsed.host.empty() || parsed.has_userinfo)
                return false;
            if (parsed.scheme == INTERNET_SCHEME_HTTPS)
                return true;
            if (allow_test_http && parsed.scheme == INTERNET_SCHEME_HTTP &&
                parsed.host == L"127.0.0.1") {
                return true;
            }
            return false;
        }

        std::wstring ResolveRedirectUrl(const ParsedUrl& base, const std::wstring& location) {
            if (location.find(L"://") != std::wstring::npos)
                return location;
            if (location.empty() || location[0] != L'/')
                return {};
            std::wstring scheme = (base.scheme == INTERNET_SCHEME_HTTPS) ? L"https://" : L"http://";
            std::wstring result = scheme + base.host;
            const bool default_port = (base.scheme == INTERNET_SCHEME_HTTPS && base.port == 443) ||
                                      (base.scheme == INTERNET_SCHEME_HTTP && base.port == 80);
            if (!default_port && base.port != 0)
                result += L":" + std::to_wstring(base.port);
            result += location;
            return result;
        }

        constexpr DWORD kCloseEventWaitMs = 2000;
        constexpr DWORD kCancelPollMs = 25;
        constexpr size_t kReadChunkSize = 16 * 1024;

        enum class AsyncEvent : int {
            None = 0,
            SendComplete,
            HeadersAvailable,
            ReadComplete,
            RequestError,
        };

        struct AsyncContext {
            std::atomic<int> refs{1};
            HANDLE event = nullptr;
            HANDLE close_event = nullptr;
            std::atomic<int> pending{static_cast<int>(AsyncEvent::None)};
            std::atomic<DWORD> bytes_read{0};
            std::atomic<DWORD> error_api{0};
            std::atomic<DWORD> error_code{0};
            uint8_t read_buf[kReadChunkSize]{};

            void AddRef() noexcept {
                refs.fetch_add(1, std::memory_order_relaxed);
            }

            void Release() noexcept {
                if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                    if (event)
                        CloseHandle(event);
                    if (close_event)
                        CloseHandle(close_event);
                    delete this;
                }
            }
        };

        void CALLBACK WinHttpStatusCallback(HINTERNET,
                                            DWORD_PTR dwContext,
                                            DWORD dwInternetStatus,
                                            LPVOID lpvStatusInformation,
                                            DWORD dwStatusInformationLength) noexcept {
            auto* ctx = reinterpret_cast<AsyncContext*>(dwContext);
            if (!ctx)
                return;

            switch (dwInternetStatus) {
            case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
                ctx->pending.store(static_cast<int>(AsyncEvent::SendComplete),
                                   std::memory_order_release);
                SetEvent(ctx->event);
                break;

            case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
                ctx->pending.store(static_cast<int>(AsyncEvent::HeadersAvailable),
                                   std::memory_order_release);
                SetEvent(ctx->event);
                break;

            case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
                ctx->bytes_read.store(dwStatusInformationLength, std::memory_order_release);
                ctx->pending.store(static_cast<int>(AsyncEvent::ReadComplete),
                                   std::memory_order_release);
                SetEvent(ctx->event);
                break;

            case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
                if (lpvStatusInformation &&
                    dwStatusInformationLength >= sizeof(WINHTTP_ASYNC_RESULT)) {
                    const auto* ar = static_cast<const WINHTTP_ASYNC_RESULT*>(lpvStatusInformation);
                    ctx->error_api.store(static_cast<DWORD>(ar->dwResult), std::memory_order_release);
                    ctx->error_code.store(ar->dwError, std::memory_order_release);
                } else {
                    ctx->error_api.store(0, std::memory_order_release);
                    ctx->error_code.store(ERROR_WINHTTP_INTERNAL_ERROR, std::memory_order_release);
                }
                ctx->pending.store(static_cast<int>(AsyncEvent::RequestError),
                                   std::memory_order_release);
                SetEvent(ctx->event);
                break;

            case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
                SetEvent(ctx->close_event);
                ctx->Release();
                break;

            default:
                break;
            }
        }

        enum class WaitOutcome {
            Signaled,
            Cancelled,
            TimedOut,
            Error,
        };

        WaitOutcome WaitForAsyncEvent(AsyncContext* ctx,
                                      uint64_t stage_deadline,
                                      uint64_t abs_deadline,
                                      const HttpOptions& options) noexcept {
            const uint64_t target = (std::min)(stage_deadline, abs_deadline);
            for (;;) {
                if (options.cancel && options.cancel->load(std::memory_order_acquire))
                    return WaitOutcome::Cancelled;
                const uint64_t now = GetTickCount64();
                if (now >= target)
                    return WaitOutcome::TimedOut;
                const uint64_t rem = target - now;
                const DWORD slice = static_cast<DWORD>(rem < kCancelPollMs ? rem : kCancelPollMs);
                const DWORD w = WaitForSingleObject(ctx->event, slice);
                if (w == WAIT_OBJECT_0)
                    return WaitOutcome::Signaled;
                if (w == WAIT_TIMEOUT)
                    continue;
                return WaitOutcome::Error;
            }
        }

        HINTERNET GetOrOpenAsyncSession(DWORD access_type, const std::wstring& user_agent,
                                        bool& out_shared) noexcept {
            out_shared = false;
            const bool is_default_ua = user_agent.empty() || user_agent == kDefaultUserAgent;
            const wchar_t* ua = is_default_ua ? kDefaultUserAgent : user_agent.c_str();

            if (!is_default_ua) {
                return WinHttpOpen(ua, access_type, WINHTTP_NO_PROXY_NAME,
                                   WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
            }

            static std::mutex s_session_mtx;
            static HINTERNET s_no_proxy_session = nullptr;
            static HINTERNET s_auto_proxy_session = nullptr;

            try {
                std::lock_guard<std::mutex> lock(s_session_mtx);
                HINTERNET& slot = (access_type == WINHTTP_ACCESS_TYPE_NO_PROXY)
                                      ? s_no_proxy_session
                                      : s_auto_proxy_session;
                if (!slot) {
                    slot = WinHttpOpen(ua, access_type, WINHTTP_NO_PROXY_NAME,
                                       WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
                }
                if (slot) {
                    out_shared = true;
                    return slot;
                }
                return nullptr;
            } catch (...) {
                return WinHttpOpen(ua, access_type, WINHTTP_NO_PROXY_NAME,
                                   WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
            }
        }

        void CloseRequestAndContext(HINTERNET& request, AsyncContext*& ctx,
                                    bool callback_owns_ref) noexcept {
            if (request) {
                WinHttpCloseHandle(request);
                request = nullptr;
            }
            if (!ctx)
                return;
            if (callback_owns_ref) {
                // Must wait until HANDLE_CLOSING before releasing caller's ref.
                // If it never arrives within 2 s, leak ctx on purpose rather than free it
                // while a WinHTTP worker thread may still invoke the callback.
                const DWORD w = WaitForSingleObject(ctx->close_event, kCloseEventWaitMs);
                if (w == WAIT_OBJECT_0) {
                    ctx->Release();
                }
            } else {
                ctx->Release();
            }
            ctx = nullptr;
        }

        bool IsCancelledOrExpired(const HttpOptions& options, uint64_t deadline) noexcept {
            if (options.cancel && options.cancel->load(std::memory_order_acquire))
                return true;
            return GetTickCount64() >= deadline;
        }

        int RemainingMs(uint64_t deadline, uint32_t cap) noexcept {
            const uint64_t now = GetTickCount64();
            if (now >= deadline)
                return 0;
            const uint64_t rem = deadline - now;
            return static_cast<int>(rem < cap ? rem : cap);
        }

        bool QueryContentLength(HINTERNET request, uint64_t& out_length) noexcept {
            out_length = 0;
            wchar_t buf[64]{};
            DWORD size = sizeof(buf);
            if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH,
                                     WINHTTP_HEADER_NAME_BY_INDEX, buf, &size,
                                     WINHTTP_NO_HEADER_INDEX)) {
                return false;
            }
            uint64_t value = 0;
            for (const wchar_t* p = buf; *p != L'\0'; ++p) {
                if (*p < L'0' || *p > L'9')
                    return false;
                value = value * 10u + static_cast<uint64_t>(*p - L'0');
            }
            out_length = value;
            return true;
        }

        std::wstring QueryLocationHeader(HINTERNET request) {
            DWORD size = 0;
            WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION,
                                WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &size,
                                WINHTTP_NO_HEADER_INDEX);
            if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0)
                return {};
            std::wstring buf(size / sizeof(wchar_t), L'\0');
            if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION,
                                     WINHTTP_HEADER_NAME_BY_INDEX, buf.data(), &size,
                                     WINHTTP_NO_HEADER_INDEX)) {
                return {};
            }
            while (!buf.empty() && buf.back() == L'\0')
                buf.pop_back();
            return buf;
        }

        std::string FormatWinHttpError(const char* stage, DWORD err) {
            return std::string(stage) + " (error " + std::to_string(err) + ")";
        }
    }

    bool IsAllowedProductionUrl(std::wstring_view url) noexcept {
        ParsedUrl parsed{};
        return CrackUrl(url, parsed) && IsAllowedSchemeAndHost(parsed, false);
    }

    bool IsAllowedRedirectUrl(std::wstring_view url, bool allow_test_http) noexcept {
        ParsedUrl parsed{};
        return CrackUrl(url, parsed) && IsAllowedSchemeAndHost(parsed, allow_test_http);
    }

    std::string GetBaseUrl() noexcept {
#ifdef DELTARING_TEST_UPDATE
        try {
            std::lock_guard<std::mutex> lock(g_test_url_mutex);
            if (!g_test_base_url.empty())
                return g_test_base_url;
        } catch (...) {
        }
#endif
        return std::string(kProductionBaseUrl);
    }

#ifdef DELTARING_TEST_UPDATE
    bool SetTestBaseUrl(std::string_view url) noexcept {
        if (!IsValidTestBaseUrl(url))
            return false;
        try {
            std::lock_guard<std::mutex> lock(g_test_url_mutex);
            g_test_base_url = std::string(url);
            return true;
        } catch (...) {
            return false;
        }
    }

    void ClearTestBaseUrl() noexcept {
        try {
            std::lock_guard<std::mutex> lock(g_test_url_mutex);
            g_test_base_url.clear();
        } catch (...) {
        }
    }
#endif

    HttpResult HttpGet(std::string_view url, const HttpOptions& options) noexcept {
        HttpResult result{};
        try {
#ifdef DELTARING_TEST_UPDATE
            const bool allow_test_http = true;
#else
            constexpr bool allow_test_http = false;
#endif
            std::wstring current_url = Utf8ToWide(url);
            ParsedUrl parsed{};
            if (!CrackUrl(current_url, parsed) || !IsAllowedSchemeAndHost(parsed, allow_test_http)) {
                result.error = "disallowed URL";
                return result;
            }

            const uint64_t deadline = GetTickCount64() + options.deadline_ms;
            if (IsCancelledOrExpired(options, deadline)) {
                result.error = "cancelled or deadline expired";
                return result;
            }

            const bool use_no_proxy = (allow_test_http && parsed.scheme == INTERNET_SCHEME_HTTP &&
                                       parsed.host == L"127.0.0.1");
            const DWORD access_type = use_no_proxy ? WINHTTP_ACCESS_TYPE_NO_PROXY
                                                   : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;

            bool session_shared = false;
            HINTERNET session = GetOrOpenAsyncSession(access_type, options.user_agent,
                                                      session_shared);
            if (!session) {
                result.error = FormatWinHttpError("WinHttpOpen failed", GetLastError());
                return result;
            }

            HINTERNET connect = nullptr;
            HINTERNET request = nullptr;
            AsyncContext* ctx = nullptr;
            bool callback_owns_ref = false;

            auto cleanup_request = [&]() noexcept {
                CloseRequestAndContext(request, ctx, callback_owns_ref);
                callback_owns_ref = false;
                if (connect) {
                    WinHttpCloseHandle(connect);
                    connect = nullptr;
                }
            };

            struct AtExit {
                HINTERNET& session;
                bool session_shared;
                decltype(cleanup_request)& clean_req;
                ~AtExit() noexcept {
                    clean_req();
                    if (session && !session_shared) {
                        WinHttpCloseHandle(session);
                        session = nullptr;
                    }
                }
            } at_exit{session, session_shared, cleanup_request};

            auto wait_error = [&](WaitOutcome w, const char* stage) {
                if (w == WaitOutcome::Cancelled)
                    result.error = "cancelled";
                else if (w == WaitOutcome::TimedOut)
                    result.error = std::string(stage) + " timed out";
                else
                    result.error = std::string(stage) + " wait failed";
            };

            int redirects = 0;
            for (;;) {
                const int connect_to = RemainingMs(deadline, options.connect_timeout_ms);
                const int recv_to = RemainingMs(deadline, options.receive_timeout_ms);
                if (IsCancelledOrExpired(options, deadline)) {
                    result.error = (options.cancel && options.cancel->load(std::memory_order_acquire))
                                       ? "cancelled"
                                       : "deadline exceeded";
                    break;
                }
                if (connect_to == 0 || recv_to == 0) {
                    result.error = "deadline exceeded";
                    break;
                }

                connect = WinHttpConnect(session, parsed.host.c_str(), parsed.port, 0);
                if (!connect) {
                    result.error = FormatWinHttpError("WinHttpConnect failed", GetLastError());
                    break;
                }

                const DWORD req_flags = (parsed.scheme == INTERNET_SCHEME_HTTPS)
                                            ? WINHTTP_FLAG_SECURE
                                            : 0;
                request = WinHttpOpenRequest(connect, L"GET", parsed.path_and_query.c_str(),
                                             nullptr, WINHTTP_NO_REFERER,
                                             WINHTTP_DEFAULT_ACCEPT_TYPES, req_flags);
                if (!request) {
                    result.error = FormatWinHttpError("WinHttpOpenRequest failed", GetLastError());
                    break;
                }

                ctx = new (std::nothrow) AsyncContext();
                if (!ctx) {
                    result.error = "out of memory";
                    break;
                }
                ctx->event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                ctx->close_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                if (!ctx->event || !ctx->close_event) {
                    result.error = FormatWinHttpError("CreateEvent failed", GetLastError());
                    break;
                }

                DWORD redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
                WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY,
                                 &redirect_policy, sizeof(redirect_policy));
                WinHttpSetTimeouts(request, connect_to, connect_to, recv_to, recv_to);

                const WINHTTP_STATUS_CALLBACK prev_cb = WinHttpSetStatusCallback(
                    request, &WinHttpStatusCallback,
                    WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES, 0);
                if (prev_cb == WINHTTP_INVALID_STATUS_CALLBACK) {
                    result.error = FormatWinHttpError("WinHttpSetStatusCallback failed",
                                                      GetLastError());
                    break;
                }

                ctx->AddRef();
                callback_owns_ref = true;
                DWORD_PTR ctx_value = reinterpret_cast<DWORD_PTR>(ctx);
                if (!WinHttpSetOption(request, WINHTTP_OPTION_CONTEXT_VALUE,
                                      &ctx_value, sizeof(ctx_value))) {
                    const DWORD err = GetLastError();
                    WinHttpSetStatusCallback(request, nullptr, 0, 0);
                    ctx->Release();
                    callback_owns_ref = false;
                    result.error = FormatWinHttpError("WINHTTP_OPTION_CONTEXT_VALUE failed", err);
                    break;
                }

                // 1. Send request (connect timeout covers DNS, proxy detection, TCP, TLS).
                ResetEvent(ctx->event);
                ctx->pending.store(static_cast<int>(AsyncEvent::None), std::memory_order_release);
                if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                        WINHTTP_NO_REQUEST_DATA, 0, 0, ctx_value)) {
                    const DWORD err = GetLastError();
                    if (err != ERROR_IO_PENDING) {
                        result.error = FormatWinHttpError("WinHttpSendRequest failed", err);
                        break;
                    }
                }
                {
                    const uint64_t stage_dl = GetTickCount64() + static_cast<uint64_t>(connect_to);
                    const WaitOutcome w = WaitForAsyncEvent(ctx, stage_dl, deadline, options);
                    if (w != WaitOutcome::Signaled) {
                        wait_error(w, "connect");
                        break;
                    }
                    const auto ev = static_cast<AsyncEvent>(
                        ctx->pending.load(std::memory_order_acquire));
                    if (ev == AsyncEvent::RequestError) {
                        result.error = FormatWinHttpError(
                            "WinHttpSendRequest failed",
                            ctx->error_code.load(std::memory_order_acquire));
                        break;
                    }
                    if (ev != AsyncEvent::SendComplete) {
                        result.error = "unexpected async state after send";
                        break;
                    }
                }

                // 2. Receive response headers.
                ResetEvent(ctx->event);
                ctx->pending.store(static_cast<int>(AsyncEvent::None), std::memory_order_release);
                if (!WinHttpReceiveResponse(request, nullptr)) {
                    const DWORD err = GetLastError();
                    if (err != ERROR_IO_PENDING) {
                        result.error = FormatWinHttpError("WinHttpReceiveResponse failed", err);
                        break;
                    }
                }
                {
                    const uint64_t stage_dl = GetTickCount64() + static_cast<uint64_t>(recv_to);
                    const WaitOutcome w = WaitForAsyncEvent(ctx, stage_dl, deadline, options);
                    if (w != WaitOutcome::Signaled) {
                        wait_error(w, "receive headers");
                        break;
                    }
                    const auto ev = static_cast<AsyncEvent>(
                        ctx->pending.load(std::memory_order_acquire));
                    if (ev == AsyncEvent::RequestError) {
                        result.error = FormatWinHttpError(
                            "WinHttpReceiveResponse failed",
                            ctx->error_code.load(std::memory_order_acquire));
                        break;
                    }
                    if (ev != AsyncEvent::HeadersAvailable) {
                        result.error = "unexpected async state after headers";
                        break;
                    }
                }

                // 3. Query status code.
                DWORD status_code = 0;
                DWORD status_size = sizeof(status_code);
                if (!WinHttpQueryHeaders(request,
                                         WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                         WINHTTP_HEADER_NAME_BY_INDEX, &status_code, &status_size,
                                         WINHTTP_NO_HEADER_INDEX)) {
                    result.error = FormatWinHttpError("status query failed", GetLastError());
                    break;
                }
                result.status_code = static_cast<int>(status_code);

                if (status_code == 301 || status_code == 302 || status_code == 303 ||
                    status_code == 307 || status_code == 308) {
                    if (redirects >= options.max_redirects) {
                        result.error = "too many redirects";
                        break;
                    }
                    const std::wstring location = QueryLocationHeader(request);
                    const std::wstring next_url = ResolveRedirectUrl(parsed, location);
                    if (next_url.empty() || !IsAllowedRedirectUrl(next_url, allow_test_http)) {
                        result.error = "disallowed redirect URL";
                        break;
                    }
                    ParsedUrl next_parsed{};
                    if (!CrackUrl(next_url, next_parsed)) {
                        result.error = "invalid redirect URL";
                        break;
                    }
                    cleanup_request();
                    parsed = std::move(next_parsed);
                    ++redirects;
                    continue;
                }

                if (status_code != 200) {
                    result.error = "HTTP status " + std::to_string(status_code);
                    break;
                }

                uint64_t content_length = 0;
                const bool has_length = QueryContentLength(request, content_length);
                if (has_length && content_length > options.max_bytes) {
                    result.error = "response exceeds size limit";
                    break;
                }

                result.body.clear();
                if (has_length && content_length > 0 && content_length <= options.max_bytes)
                    result.body.reserve(static_cast<size_t>(content_length));

                // 4. Read body chunks asynchronously.
                bool read_ok = true;
                for (;;) {
                    if (IsCancelledOrExpired(options, deadline)) {
                        result.error = (options.cancel &&
                                        options.cancel->load(std::memory_order_acquire))
                                           ? "cancelled"
                                           : "deadline exceeded";
                        read_ok = false;
                        break;
                    }
                    const int read_to = RemainingMs(deadline, options.receive_timeout_ms);
                    if (read_to == 0) {
                        result.error = "deadline exceeded";
                        read_ok = false;
                        break;
                    }

                    ResetEvent(ctx->event);
                    ctx->pending.store(static_cast<int>(AsyncEvent::None),
                                       std::memory_order_release);
                    ctx->bytes_read.store(0, std::memory_order_release);
                    if (!WinHttpReadData(request, ctx->read_buf,
                                         static_cast<DWORD>(sizeof(ctx->read_buf)), nullptr)) {
                        const DWORD err = GetLastError();
                        if (err != ERROR_IO_PENDING) {
                            result.error = FormatWinHttpError("WinHttpReadData failed", err);
                            read_ok = false;
                            break;
                        }
                    }

                    const uint64_t stage_dl = GetTickCount64() + static_cast<uint64_t>(read_to);
                    const WaitOutcome w = WaitForAsyncEvent(ctx, stage_dl, deadline, options);
                    if (w != WaitOutcome::Signaled) {
                        wait_error(w, "read body");
                        read_ok = false;
                        break;
                    }
                    const auto ev = static_cast<AsyncEvent>(
                        ctx->pending.load(std::memory_order_acquire));
                    if (ev == AsyncEvent::RequestError) {
                        result.error = FormatWinHttpError(
                            "WinHttpReadData failed",
                            ctx->error_code.load(std::memory_order_acquire));
                        read_ok = false;
                        break;
                    }
                    if (ev != AsyncEvent::ReadComplete) {
                        result.error = "unexpected async state after read";
                        read_ok = false;
                        break;
                    }

                    const DWORD got = ctx->bytes_read.load(std::memory_order_acquire);
                    if (got == 0)
                        break;
                    if (result.body.size() + got > options.max_bytes) {
                        result.error = "response exceeds size limit";
                        read_ok = false;
                        break;
                    }
                    result.body.insert(result.body.end(), ctx->read_buf, ctx->read_buf + got);
                    if (options.progress)
                        options.progress(result.body.size(), has_length ? content_length : 0);
                }

                if (read_ok && has_length && result.body.size() != content_length) {
                    result.error = "truncated response";
                    read_ok = false;
                }

                if (read_ok)
                    result.ok = true;
                else
                    result.body.clear();
                break;
            }

            return result;
        } catch (...) {
            result.ok = false;
            result.body.clear();
            result.error = "unexpected exception";
            return result;
        }
    }
}
