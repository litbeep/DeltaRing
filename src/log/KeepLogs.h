#pragma once

#include <Windows.h>
#include <string>

namespace AlphaRing::Log {
    // Rotates an existing non-empty log file before opening a fresh one:
    // x/name.ext -> x/name.1.ext, 1 -> 2, ... up to keep (oldest deleted).
    inline void KeepOldLog(const std::string& path, int keep) {
        if (path.empty() || keep <= 0) return;

        try {
            WIN32_FILE_ATTRIBUTE_DATA info{};
            if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &info)) return;
            if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) return;
            // Don't shift older logs away for an empty file.
            if (info.nFileSizeHigh == 0 && info.nFileSizeLow == 0) return;

            const size_t sep = path.find_last_of("\\/");
            const size_t dot = path.find_last_of('.');
            const bool has_ext = dot != std::string::npos && (sep == std::string::npos || dot > sep);
            const std::string stem = has_ext ? path.substr(0, dot) : path;
            const std::string ext = has_ext ? path.substr(dot) : std::string{};
            auto numbered = [&](int n) { return stem + "." + std::to_string(n) + ext; };

            // Claim the current file first; if another instance still holds it open, leave the history untouched.
            if (!MoveFileExA(path.c_str(), numbered(0).c_str(), MOVEFILE_REPLACE_EXISTING)) return;

            DeleteFileA(numbered(keep).c_str());
            for (int i = keep - 1; i >= 0; --i) {
                MoveFileExA(numbered(i).c_str(), numbered(i + 1).c_str(), MOVEFILE_REPLACE_EXISTING);
            }
        } catch (...) {
        }
    }
}
