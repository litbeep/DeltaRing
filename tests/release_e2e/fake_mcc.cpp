#include <Windows.h>
#include <WtsApi32.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#pragma comment(lib, "wtsapi32.lib")

namespace {
    DWORD g_entry_tid = 0;

    bool CheckEntryBytesMatchFile(const uint8_t* mem_entry, uint32_t entry_rva) {
        wchar_t exe_path[MAX_PATH]{};
        const DWORD len = GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
        if (len == 0 || len >= MAX_PATH)
            return false;

        HANDLE file = CreateFileW(exe_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return false;

        LARGE_INTEGER size_li{};
        if (!GetFileSizeEx(file, &size_li) || size_li.QuadPart < 0 ||
            size_li.QuadPart > 64 * 1024 * 1024) {
            CloseHandle(file);
            return false;
        }

        std::vector<uint8_t> disk(static_cast<size_t>(size_li.QuadPart));
        DWORD total = 0;
        while (total < disk.size()) {
            DWORD got = 0;
            if (!ReadFile(file, disk.data() + total,
                          static_cast<DWORD>(disk.size() - total), &got, nullptr) || got == 0) {
                CloseHandle(file);
                return false;
            }
            total += got;
        }
        CloseHandle(file);

        if (disk.size() < sizeof(IMAGE_DOS_HEADER))
            return false;
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(disk.data());
        if (dos->e_magic != IMAGE_DOS_SIGNATURE)
            return false;
        if (static_cast<size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > disk.size())
            return false;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(disk.data() + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE)
            return false;

        const auto* sec = IMAGE_FIRST_SECTION(nt);
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
            const uint32_t va = sec[i].VirtualAddress;
            const uint32_t vsize = sec[i].Misc.VirtualSize ? sec[i].Misc.VirtualSize
                                                           : sec[i].SizeOfRawData;
            if (entry_rva >= va && entry_rva + 14 <= va + vsize) {
                const uint32_t file_off = sec[i].PointerToRawData + (entry_rva - va);
                if (static_cast<size_t>(file_off) + 14 > disk.size())
                    return false;
                return std::memcmp(mem_entry, disk.data() + file_off, 14) == 0;
            }
        }
        return false;
    }

    double MsSinceProcessCreation() {
        FILETIME created{}, exited{}, kernel{}, user{}, now{};
        if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
            return -1.0;
        GetSystemTimeAsFileTime(&now);

        ULARGE_INTEGER c{}, n{};
        c.LowPart = created.dwLowDateTime;
        c.HighPart = created.dwHighDateTime;
        n.LowPart = now.dwLowDateTime;
        n.HighPart = now.dwHighDateTime;
        if (n.QuadPart < c.QuadPart)
            return 0.0;
        return static_cast<double>(n.QuadPart - c.QuadPart) / 10000.0;
    }
}

extern "C" int mainCRTStartup();

// Custom entry point so we capture the exact thread id where the entry detour ran.
extern "C" int __fastcall FakeEntry(void*) {
    g_entry_tid = GetCurrentThreadId();
    return mainCRTStartup();
}

int main() {
    const double ms_to_main = MsSinceProcessCreation();
    const DWORD main_tid = GetCurrentThreadId();

    const BOOL wts_ok = WTSRegisterSessionNotification(nullptr, NOTIFY_FOR_THIS_SESSION);
    const DWORD wts_err = GetLastError();

    auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const uint32_t entry_rva = nt->OptionalHeader.AddressOfEntryPoint;
    const uint8_t* entry = base + entry_rva;

    MEMORY_BASIC_INFORMATION mbi{};
    const bool query_ok = VirtualQuery(entry, &mbi, sizeof(mbi)) != 0;
    const bool entry_protect_normal = query_ok && mbi.Protect == PAGE_EXECUTE_READ;
    const bool entry_bytes_match = CheckEntryBytesMatchFile(entry, entry_rva);

    HMODULE mod = GetModuleHandleW(L"DeltaRing.dll");
    const bool mod_loaded = mod != nullptr;
    const char* fake_version = "";
    if (mod) {
        using FnFakeVersion = const char* (__cdecl*)();
        auto fn = reinterpret_cast<FnFakeVersion>(GetProcAddress(mod, "FakeVersion"));
        if (fn) {
            const char* v = fn();
            if (v)
                fake_version = v;
        }
    }

    std::printf(
        "{\"main_ran\":true,\"main_tid\":%lu,\"entry_tid\":%lu,"
        "\"mod_loaded\":%s,\"fake_version\":\"%s\","
        "\"entry_bytes_match\":%s,\"entry_protect_normal\":%s,"
        "\"ms_to_main\":%.2f,\"wts_result\":%d,\"wts_last_error\":%lu}\n",
        main_tid,
        g_entry_tid,
        mod_loaded ? "true" : "false",
        fake_version,
        entry_bytes_match ? "true" : "false",
        entry_protect_normal ? "true" : "false",
        ms_to_main,
        wts_ok ? 1 : 0,
        wts_err);
    std::fflush(stdout);
    return 0;
}
