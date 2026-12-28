#include "installer/Exclusion.h"
#include "installer/Window.h"

#include "common/Http.h"

#include <Windows.h>
#include <shellapi.h>

#include <string>

namespace {
#ifdef DELTARING_TEST_UPDATE
    std::string ReadEnvUtf8(const wchar_t* name) {
        wchar_t buf[1024]{};
        const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
        if (n == 0 || n >= std::size(buf))
            return {};
        const int bytes = WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(n),
                                              nullptr, 0, nullptr, nullptr);
        if (bytes <= 0)
            return {};
        std::string out(static_cast<size_t>(bytes), '\0');
        WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(n), out.data(), bytes, nullptr, nullptr);
        return out;
    }

    std::wstring ReadEnvWide(const wchar_t* name) {
        wchar_t buf[1024]{};
        const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
        if (n == 0 || n >= std::size(buf))
            return {};
        return std::wstring(buf, n);
    }
#endif
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show_cmd) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    if (argc > 1) {
        bool add = false;
        std::wstring dir;
        if (DeltaRing::Setup::ParseExclusionCommandLine(argc, argv, add, dir)) {
            LocalFree(argv);
            return DeltaRing::Setup::RunElevatedExclusionWorker(add, dir);
        }

#ifdef DELTARING_TEST_UPDATE
        if (argc == 3 && wcscmp(argv[1], L"--shot") == 0 && argv[2][0] != L'\0') {
            DeltaRing::Setup::WindowOptions opts{};
            opts.shot_path = argv[2];
            opts.game_dir_override = ReadEnvWide(L"DELTARING_TEST_GAME");
            const std::string test_url = ReadEnvUtf8(L"DELTARING_TEST_URL");
            if (!test_url.empty())
                DeltaRing::SetTestBaseUrl(test_url);
            LocalFree(argv);
            return DeltaRing::Setup::RunSetupWindow(instance, show_cmd, opts);
        }
#endif

        LocalFree(argv);
        return static_cast<int>(DeltaRing::Setup::ExclusionExitCode::BadArgs);
    }

    if (argv)
        LocalFree(argv);

    DeltaRing::Setup::WindowOptions opts{};
#ifdef DELTARING_TEST_UPDATE
    opts.game_dir_override = ReadEnvWide(L"DELTARING_TEST_GAME");
    const std::string test_url = ReadEnvUtf8(L"DELTARING_TEST_URL");
    if (!test_url.empty())
        DeltaRing::SetTestBaseUrl(test_url);
#endif

    return DeltaRing::Setup::RunSetupWindow(instance, show_cmd, opts);
}
