// Replaces the toolhelp thread listing for everything linked into this DLL, above all MinHook, which lists all threads each
// time it enables a hook.
//
// Why: the Windows version maps memory through ntdll!NtMapViewOfSection on every step. MCC loads chrome_elf.dll during startup,
// which redirects that function before it has stored the original pointer. A hook enabled in that gap calls address 0 and MCC dies
// (Thread32Next -> chrome_elf -> null). NtQuerySystemInformation returns the same list without mapping anything.
//
// The linker prefers these definitions over kernel32.lib because MinHook imports the plain names.

#include <Windows.h>
#include <winternl.h>
#include <tlhelp32.h>

#include <memory>
#include <vector>

namespace {
    // A snapshot is always read on the thread that took it, so the list can live there. The returned handle is a plain event,
    // which gives callers something valid to pass to CloseHandle.
    thread_local std::vector<DWORD> t_threads;
    thread_local size_t t_next = 0;

    using NtQuerySystemInformationFn = NTSTATUS(NTAPI*)(ULONG, PVOID, ULONG, PULONG);

    bool ListOwnThreads(std::vector<DWORD>& out) {
        static const auto query = reinterpret_cast<NtQuerySystemInformationFn>(
            GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation"));
        constexpr NTSTATUS k_length_mismatch = static_cast<NTSTATUS>(0xC0000004);
        if (!query) return false;

        std::unique_ptr<BYTE[]> buffer;
        ULONG size = 1024 * 1024;
        NTSTATUS status;
        do {
            buffer.reset(new BYTE[size]);
            ULONG needed = 0;
            status = query(SystemProcessInformation, buffer.get(), size, &needed);
            size = (needed > size ? needed : size) + 256 * 1024;
        } while (status == k_length_mismatch && size < 64 * 1024 * 1024);
        if (status < 0) return false;

        out.clear();
        const auto self = reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(GetCurrentProcessId()));
        for (const BYTE* p = buffer.get();;) {
            const auto process = reinterpret_cast<const SYSTEM_PROCESS_INFORMATION*>(p);
            if (process->UniqueProcessId == self) {
                const auto threads = reinterpret_cast<const SYSTEM_THREAD_INFORMATION*>(process + 1);
                for (ULONG i = 0; i < process->NumberOfThreads; ++i)
                    out.push_back(static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(threads[i].ClientId.UniqueThread)));
                return true;
            }
            if (process->NextEntryOffset == 0) return false;
            p += process->NextEntryOffset;
        }
    }
}

// Lists this process's threads only; every caller filters on that anyway.
extern "C" HANDLE WINAPI CreateToolhelp32Snapshot(DWORD flags, DWORD) {
    if (flags != TH32CS_SNAPTHREAD) {
        SetLastError(ERROR_NOT_SUPPORTED);
        return INVALID_HANDLE_VALUE;
    }
    t_next = 0;
    if (!ListOwnThreads(t_threads)) {
        SetLastError(ERROR_GEN_FAILURE);
        return INVALID_HANDLE_VALUE;
    }
    HANDLE handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    return handle ? handle : INVALID_HANDLE_VALUE;
}

extern "C" BOOL WINAPI Thread32Next(HANDLE, LPTHREADENTRY32 entry) {
    if (!entry || t_next >= t_threads.size()) {
        SetLastError(ERROR_NO_MORE_FILES);
        return FALSE;
    }
    *entry = {};
    entry->dwSize = sizeof(*entry);
    entry->th32ThreadID = t_threads[t_next++];
    entry->th32OwnerProcessID = GetCurrentProcessId();
    return TRUE;
}

extern "C" BOOL WINAPI Thread32First(HANDLE snapshot, LPTHREADENTRY32 entry) {
    t_next = 0;
    return Thread32Next(snapshot, entry);
}
