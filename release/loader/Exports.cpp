#include <Windows.h>
#include <WtsApi32.h>

#include <cstring>

namespace {
    // Resolved lazily on first call so DllMain never calls LoadLibrary under the loader lock.
    SRWLOCK g_wts_lock = SRWLOCK_INIT;
    bool g_wts_attempted = false;
    HMODULE g_wts_module = nullptr;

    using FnRegisterSessionNotification = BOOL(WINAPI*)(HWND, DWORD);
    using FnUnRegisterSessionNotification = BOOL(WINAPI*)(HWND);
    using FnQueryUserToken = BOOL(WINAPI*)(ULONG, PHANDLE);
    using FnQuerySessionInformationW = BOOL(WINAPI*)(HANDLE, DWORD, WTS_INFO_CLASS, LPWSTR*, DWORD*);
    using FnFreeMemory = void(WINAPI*)(PVOID);

    FnRegisterSessionNotification g_fn_register = nullptr;
    FnUnRegisterSessionNotification g_fn_unregister = nullptr;
    FnQueryUserToken g_fn_query_token = nullptr;
    FnQuerySessionInformationW g_fn_query_info = nullptr;
    FnFreeMemory g_fn_free = nullptr;

    void EnsureWtsLoaded() noexcept {
        AcquireSRWLockShared(&g_wts_lock);
        const bool done = g_wts_attempted;
        ReleaseSRWLockShared(&g_wts_lock);
        if (done)
            return;

        AcquireSRWLockExclusive(&g_wts_lock);
        if (!g_wts_attempted) {
            g_wts_attempted = true;
            wchar_t sys_dir[MAX_PATH]{};
            const UINT len = GetSystemDirectoryW(sys_dir, MAX_PATH);
            constexpr wchar_t kSuffix[] = L"\\wtsapi32.dll";
            const size_t suffix_len = (sizeof(kSuffix) / sizeof(wchar_t)) - 1;
            if (len > 0 && static_cast<size_t>(len) + suffix_len < MAX_PATH) {
                std::memcpy(sys_dir + len, kSuffix, (suffix_len + 1) * sizeof(wchar_t));
                g_wts_module = LoadLibraryExW(sys_dir, nullptr, 0);
                if (g_wts_module) {
                    g_fn_register = reinterpret_cast<FnRegisterSessionNotification>(
                        GetProcAddress(g_wts_module, "WTSRegisterSessionNotification"));
                    g_fn_unregister = reinterpret_cast<FnUnRegisterSessionNotification>(
                        GetProcAddress(g_wts_module, "WTSUnRegisterSessionNotification"));
                    g_fn_query_token = reinterpret_cast<FnQueryUserToken>(
                        GetProcAddress(g_wts_module, "WTSQueryUserToken"));
                    g_fn_query_info = reinterpret_cast<FnQuerySessionInformationW>(
                        GetProcAddress(g_wts_module, "WTSQuerySessionInformationW"));
                    g_fn_free = reinterpret_cast<FnFreeMemory>(
                        GetProcAddress(g_wts_module, "WTSFreeMemory"));
                }
            }
        }
        ReleaseSRWLockExclusive(&g_wts_lock);
    }
}

extern "C" {
#pragma comment(linker, "/EXPORT:WTSRegisterSessionNotification=WTSRegisterSessionNotificationLoader")
BOOL WINAPI WTSRegisterSessionNotificationLoader(HWND hWnd, DWORD dwFlags) noexcept {
    EnsureWtsLoaded();
    if (!g_fn_register) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return FALSE;
    }
    return g_fn_register(hWnd, dwFlags);
}

#pragma comment(linker, "/EXPORT:WTSUnRegisterSessionNotification=WTSUnRegisterSessionNotificationLoader")
BOOL WINAPI WTSUnRegisterSessionNotificationLoader(HWND hWnd) noexcept {
    EnsureWtsLoaded();
    if (!g_fn_unregister) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return FALSE;
    }
    return g_fn_unregister(hWnd);
}

#pragma comment(linker, "/EXPORT:WTSQueryUserToken=WTSQueryUserTokenLoader")
BOOL WINAPI WTSQueryUserTokenLoader(ULONG SessionId, PHANDLE phToken) noexcept {
    EnsureWtsLoaded();
    if (!g_fn_query_token) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return FALSE;
    }
    return g_fn_query_token(SessionId, phToken);
}

#pragma comment(linker, "/EXPORT:WTSQuerySessionInformationW=WTSQuerySessionInformationWLoader")
BOOL WINAPI WTSQuerySessionInformationWLoader(HANDLE hServer, DWORD SessionId,
                                              WTS_INFO_CLASS WTSInfoClass,
                                              LPWSTR* ppBuffer, DWORD* pBytesReturned) noexcept {
    EnsureWtsLoaded();
    if (!g_fn_query_info) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return FALSE;
    }
    return g_fn_query_info(hServer, SessionId, WTSInfoClass, ppBuffer, pBytesReturned);
}

#pragma comment(linker, "/EXPORT:WTSFreeMemory=WTSFreeMemoryLoader")
void WINAPI WTSFreeMemoryLoader(PVOID pMemory) noexcept {
    EnsureWtsLoaded();
    if (g_fn_free)
        g_fn_free(pMemory);
}
}
