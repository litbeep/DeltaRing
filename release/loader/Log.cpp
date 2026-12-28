#include "loader/Log.h"

#include <Windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace DeltaRing::Loader {
    namespace {
        SRWLOCK g_log_lock = SRWLOCK_INIT;
        wchar_t g_log_path[MAX_PATH]{};
        HANDLE g_log_file = INVALID_HANDLE_VALUE;
        bool g_log_ready = false;

        void WriteRaw(std::string_view message) noexcept {
            if (!g_log_ready || g_log_file == INVALID_HANDLE_VALUE)
                return;

            SYSTEMTIME st{};
            GetSystemTime(&st);

            char header[64]{};
            const int hlen = std::snprintf(
                header, sizeof(header), "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ ",
                st.wYear, st.wMonth, st.wDay,
                st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
            if (hlen <= 0)
                return;

            DWORD written = 0;
            WriteFile(g_log_file, header, static_cast<DWORD>(hlen), &written, nullptr);
            if (!message.empty()) {
                WriteFile(g_log_file, message.data(), static_cast<DWORD>(message.size()),
                          &written, nullptr);
            }
            WriteFile(g_log_file, "\r\n", 2, &written, nullptr);
        }
    }

    void LogInit(std::wstring_view dir) noexcept {
        AcquireSRWLockExclusive(&g_log_lock);
        if (g_log_file != INVALID_HANDLE_VALUE) {
            CloseHandle(g_log_file);
            g_log_file = INVALID_HANDLE_VALUE;
        }
        g_log_ready = false;
        g_log_path[0] = L'\0';

        constexpr wchar_t kName[] = L"deltaring_update.log";
        const size_t name_len = (sizeof(kName) / sizeof(wchar_t)) - 1;
        const bool need_sep = !dir.empty() && dir.back() != L'\\' && dir.back() != L'/';
        const size_t total = dir.size() + (need_sep ? 1 : 0) + name_len;
        if (!dir.empty() && total < MAX_PATH) {
            size_t pos = 0;
            std::memcpy(g_log_path, dir.data(), dir.size() * sizeof(wchar_t));
            pos += dir.size();
            if (need_sep)
                g_log_path[pos++] = L'\\';
            std::memcpy(g_log_path + pos, kName, (name_len + 1) * sizeof(wchar_t));

            HANDLE file = CreateFileW(g_log_path, GENERIC_WRITE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file != INVALID_HANDLE_VALUE) {
                g_log_file = file;
                g_log_ready = true;
            }
        }
        ReleaseSRWLockExclusive(&g_log_lock);
    }

    void LogLine(std::string_view message) noexcept {
        AcquireSRWLockExclusive(&g_log_lock);
        WriteRaw(message);
        ReleaseSRWLockExclusive(&g_log_lock);
    }

    void LogFmt(const char* fmt, ...) noexcept {
        if (!fmt)
            return;
        char buf[1024]{};
        va_list args;
        va_start(args, fmt);
        const int n = std::vsnprintf(buf, sizeof(buf), fmt, args);
        va_end(args);
        if (n <= 0)
            return;
        const size_t len = (static_cast<size_t>(n) < sizeof(buf))
                               ? static_cast<size_t>(n)
                               : sizeof(buf) - 1;
        LogLine(std::string_view(buf, len));
    }
}
