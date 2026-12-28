#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace DeltaRing {
    inline constexpr char kProductionBaseUrl[] = "https://github.com/litbeep/DeltaRing/releases";
    inline constexpr wchar_t kDefaultUserAgent[] = L"DeltaRing";

    struct HttpOptions {
        uint32_t connect_timeout_ms = 10000; // up to the first byte of the answer
        uint32_t receive_timeout_ms = 10000; // per-read stall limit
        uint32_t deadline_ms = 120000;       // absolute wall-clock deadline
        size_t max_bytes = 64 * 1024 * 1024;
        int max_redirects = 5;
        std::atomic<bool>* cancel = nullptr;
        std::function<void(uint64_t received, uint64_t total)> progress;
        std::wstring user_agent = kDefaultUserAgent;
    };

    struct HttpResult {
        bool ok = false;
        int status_code = 0;
        std::vector<uint8_t> body;
        std::string error;
    };

    // URL policy check exposed for unit testing.
    // Production mode requires https://, a valid host, and no embedded userinfo.
    bool IsAllowedProductionUrl(std::wstring_view url) noexcept;
    bool IsAllowedRedirectUrl(std::wstring_view url, bool allow_test_http) noexcept;

    std::string GetBaseUrl() noexcept;

#ifdef DELTARING_TEST_UPDATE
    // Accepts only http://127.0.0.1:<port> (no path/query/fragment).
    bool SetTestBaseUrl(std::string_view url) noexcept;
    void ClearTestBaseUrl() noexcept;
#endif

    HttpResult HttpGet(std::string_view url, const HttpOptions& options = {}) noexcept;
}
