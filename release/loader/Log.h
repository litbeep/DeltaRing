#pragma once

#include <string_view>

namespace DeltaRing::Loader {
    // Opens (truncating) deltaring_update.log inside dir. Best effort, never throws.
    void LogInit(std::wstring_view dir) noexcept;

    // Appends a UTC-timestamped line to the log. Safe across threads, never throws.
    void LogLine(std::string_view message) noexcept;

    // Appends a formatted line using a printf-style format string. Never throws.
    void LogFmt(const char* fmt, ...) noexcept;
}
