#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

namespace DeltaRing::Loader {
    // Plain Win32 progress window running on its own thread.
    // All drawing/colours live in one Theme block inside Window.cpp for later restyling.
    class ProgressWindow {
    public:
        ProgressWindow() noexcept = default;
        ~ProgressWindow() noexcept;

        ProgressWindow(const ProgressWindow&) = delete;
        ProgressWindow& operator=(const ProgressWindow&) = delete;

        // Starts the UI thread and displays "Updating DeltaRing to <version>".
        void Open(const std::wstring& version,
                  std::shared_ptr<std::atomic<bool>> cancel) noexcept;

        // Updates progress bar and percent label (thread-safe, non-blocking).
        void SetProgress(uint64_t received, uint64_t total) noexcept;

        // Closes the window and waits for its thread to exit.
        void Close() noexcept;

    private:
        struct Impl;
        Impl* impl_ = nullptr;
    };

    // Shows a notice that DeltaRing.dll could not be loaded (with a hint to run Setup).
    // Auto-closes after 15 seconds or when the user clicks OK / presses Esc.
    void ShowMissingModNotice(const std::wstring& reason) noexcept;
}
