#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>

#include "bench/Bench.h"
#include "bench/NetSim.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "MinHook.h"
#include "input/Input.h"
#include "log/Log.h"
#include "mcc/mcc.h"
#include "mcc/CDeviceManager.h"
#include "mcc/CGameEngine.h"
#include "mcc/module/entry/halo1/halo1.h"
#include "mcc/online/Halo1PlayerProbe.h"
#include "mcc/online/Online.h"
#include "mcc/settings/MenuSettings.h"

#pragma comment(lib, "Ws2_32.lib")
#pragma comment(lib, "Ole32.lib")

namespace AlphaRing::Bench {
    namespace {
        constexpr DWORD kEarlyFailCode = 0xD12B;
        constexpr size_t kMaxLineBytes = 1024;
        constexpr size_t kMaxMembers = 16;
        constexpr size_t kMaxLanEntries = 64;
        constexpr size_t kLanStride = 176;

        constexpr uintptr_t kRvaMutexHandle = 0x3CF1208;
        constexpr uintptr_t kRvaPartyPtr    = 0x4000D08;
        constexpr uintptr_t kRvaSquadGate   = 0x3F925A0;
        constexpr uintptr_t kRvaLifecycle   = 0x3F925E8;
        constexpr uintptr_t kRvaSquadBase   = 0x3F92770;
        constexpr uintptr_t kRvaJoinPlayer  = 0x250CA8;
        constexpr uintptr_t kRvaSetMode     = 0x1FD3AC;
        constexpr uintptr_t kRvaUpdateHook  = 0x2DA77C;
        constexpr uintptr_t kRvaLocalXuid   = 0x242BBC;
        constexpr uintptr_t kRvaLanNet      = 0x473744;

        constexpr int kPartyModeOffset = 3720;

        struct PrologueCheck {
            uintptr_t rva;
            uint8_t bytes[16];
        };

        constexpr PrologueCheck kPrologues[] = {
            { kRvaJoinPlayer, { 0x48, 0x8b, 0xc4, 0x55, 0x57, 0x41, 0x54, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8d, 0x68, 0xa1, 0x48 } },
            { kRvaSetMode,    { 0x48, 0x83, 0xec, 0x28, 0x8b, 0xc1, 0x48, 0x8b, 0x0d, 0x4f, 0x39, 0xe0, 0x03, 0x39, 0x81, 0x88 } },
            { kRvaUpdateHook, { 0x40, 0x53, 0x48, 0x83, 0xec, 0x40, 0x48, 0xc7, 0x44, 0x24, 0x20, 0xfe, 0xff, 0xff, 0xff, 0x48 } },
            { kRvaLocalXuid,  { 0x4c, 0x8b, 0xdc, 0x57, 0x48, 0x83, 0xec, 0x60, 0x49, 0xc7, 0x43, 0xc8, 0xfe, 0xff, 0xff, 0xff } },
            { kRvaLanNet,     { 0x40, 0x53, 0x48, 0x83, 0xec, 0x30, 0x48, 0xc7, 0x44, 0x24, 0x20, 0xfe, 0xff, 0xff, 0xff, 0x48 } },
        };

        struct FolderRedirect {
            GUID id;
            const wchar_t* sub;
        };

        // Redirected under %USERPROFILE% so bench instances never touch the user's real profile.
        constexpr FolderRedirect kFolderRedirects[] = {
            // FOLDERID_LocalAppDataLow
            { { 0xA520A1A4, 0x1780, 0x4FF6, { 0xBD, 0x18, 0x16, 0x73, 0x43, 0xC5, 0xAF, 0x16 } }, L"AppData\\LocalLow" },
            // FOLDERID_LocalAppData
            { { 0xF1B32785, 0x6FBA, 0x4FCF, { 0x9D, 0x55, 0x7B, 0x8E, 0x7F, 0x15, 0x70, 0x91 } }, L"AppData\\Local" },
            // FOLDERID_RoamingAppData
            { { 0x3EB685DB, 0x65F9, 0x4CF6, { 0xA0, 0x3A, 0xE3, 0xEF, 0x65, 0x72, 0x9F, 0x3D } }, L"AppData\\Roaming" },
            // FOLDERID_Documents
            { { 0xFDD39AD0, 0x238F, 0x46AF, { 0xAD, 0xB4, 0x6C, 0x85, 0x48, 0x03, 0x69, 0xC7 } }, L"Documents" },
            // FOLDERID_SavedGames
            { { 0x4C5C32FF, 0xBB9D, 0x43B0, { 0xB5, 0xB4, 0x2D, 0x72, 0xE5, 0x4E, 0xAA, 0xA4 } }, L"Saved Games" },
        };

        using SHGetKnownFolderPathFn = HRESULT(WINAPI*)(REFKNOWNFOLDERID, DWORD, HANDLE, PWSTR*);
        using UpdateFn = __int64(__fastcall*)();
        using SetModeFn = void(__fastcall*)(int);
        using JoinPlayerFn = void(__fastcall*)(void*, uint64_t);
        using LocalXuidFn = uint64_t(__fastcall*)(void*);
        using LanNetFn = void*(__fastcall*)();
        using MemberFirstFn = void*(__fastcall*)(int*);
        using MemberNextFn = void*(__fastcall*)(int*);
        using MemberXuidFn = uint64_t(__fastcall*)(int*);

        bool g_enabled = false;
        uint16_t g_port = 0;
        wchar_t g_userProfile[1024] = {};
        SHGetKnownFolderPathFn g_origSHGetKnownFolderPath = nullptr;

        uintptr_t g_base = 0;
        bool g_mccReady = false;
        UpdateFn g_origUpdate = nullptr;
        SetModeFn g_setMode = nullptr;
        JoinPlayerFn g_joinPlayer = nullptr;
        LocalXuidFn g_getLocalXuid = nullptr;
        LanNetFn g_getLanNet = nullptr;
        MemberFirstFn g_memberFirst = nullptr;
        MemberNextFn g_memberNext = nullptr;
        MemberXuidFn g_memberXuid = nullptr;

        struct PendingCmd {
            std::string line;
            std::mutex mtx;
            std::condition_variable cv;
            bool done = false;
            bool cancelled = false;
            std::string reply;
        };

        std::mutex g_cmdMutex;
        std::shared_ptr<PendingCmd> g_pendingCmd;

        std::mutex g_padMutex;
        struct Pad {
            XINPUT_GAMEPAD state = {};
            DWORD packet = 1;
            ULONGLONG until = 0;
            bool held = false;
        };
        Pad g_pads[4];
        int g_padCount = 1; // connected ones: one per local player (split)

        static bool AsciiEqI(const char* a, const char* b) {
            while (*a && *b) {
                char ca = (*a >= 'A' && *a <= 'Z') ? static_cast<char>(*a + 32) : *a;
                char cb = (*b >= 'A' && *b <= 'Z') ? static_cast<char>(*b + 32) : *b;
                if (ca != cb) return false;
                ++a;
                ++b;
            }
            return *a == *b;
        }

        static bool ParsePort(const wchar_t* s, uint16_t* out) {
            if (!s || !*s) return false;
            unsigned val = 0;
            for (const wchar_t* p = s; *p; ++p) {
                if (*p < L'0' || *p > L'9') return false;
                val = val * 10u + static_cast<unsigned>(*p - L'0');
                if (val > 65535u) return false;
            }
            if (val < 1024u) return false;
            *out = static_cast<uint16_t>(val);
            return true;
        }

        static bool GuidEqual(const GUID& a, const GUID& b) {
            return memcmp(&a, &b, sizeof(GUID)) == 0;
        }

        static HRESULT WINAPI SHGetKnownFolderPathHook(
            REFKNOWNFOLDERID rfid,
            DWORD dwFlags,
            HANDLE hToken,
            PWSTR* ppszPath) {
            if (ppszPath) {
                for (size_t i = 0; i < sizeof(kFolderRedirects) / sizeof(kFolderRedirects[0]); ++i) {
                    if (GuidEqual(rfid, kFolderRedirects[i].id)) {
                        const wchar_t* sub = kFolderRedirects[i].sub;
                        size_t profLen = wcslen(g_userProfile);
                        size_t subLen = wcslen(sub);
                        size_t total = profLen + 1 + subLen + 1;
                        auto* buf = static_cast<PWSTR>(CoTaskMemAlloc(total * sizeof(wchar_t)));
                        if (!buf) return E_OUTOFMEMORY;
                        memcpy(buf, g_userProfile, profLen * sizeof(wchar_t));
                        buf[profLen] = L'\\';
                        memcpy(buf + profLen + 1, sub, subLen * sizeof(wchar_t));
                        buf[profLen + 1 + subLen] = L'\0';
                        *ppszPath = buf;
                        return S_OK;
                    }
                }
            }
            return g_origSHGetKnownFolderPath(rfid, dwFlags, hToken, ppszPath);
        }

        static bool PatchKnownFolderIAT() {
            auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            if (!base) return false;

            auto* dos = reinterpret_cast<PIMAGE_DOS_HEADER>(base);
            if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;

            auto* nt = reinterpret_cast<PIMAGE_NT_HEADERS64>(base + dos->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

            const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
            if (!dir.VirtualAddress || !dir.Size) return false;

            auto* desc = reinterpret_cast<PIMAGE_IMPORT_DESCRIPTOR>(base + dir.VirtualAddress);
            for (; desc->Name != 0; ++desc) {
                const char* dllName = reinterpret_cast<const char*>(base + desc->Name);
                if (!AsciiEqI(dllName, "SHELL32.dll")) continue;
                if (!desc->OriginalFirstThunk || !desc->FirstThunk) return false;

                auto* orig = reinterpret_cast<PIMAGE_THUNK_DATA64>(base + desc->OriginalFirstThunk);
                auto* iat = reinterpret_cast<PIMAGE_THUNK_DATA64>(base + desc->FirstThunk);
                for (; orig->u1.AddressOfData != 0; ++orig, ++iat) {
                    if (IMAGE_SNAP_BY_ORDINAL64(orig->u1.Ordinal)) continue;
                    auto* imp = reinterpret_cast<PIMAGE_IMPORT_BY_NAME>(base + orig->u1.AddressOfData);
                    if (strcmp(imp->Name, "SHGetKnownFolderPath") != 0) continue;

                    g_origSHGetKnownFolderPath = reinterpret_cast<SHGetKnownFolderPathFn>(iat->u1.Function);
                    DWORD oldProt = 0;
                    if (!VirtualProtect(&iat->u1.Function, sizeof(ULONG_PTR), PAGE_READWRITE, &oldProt)) {
                        return false;
                    }
                    iat->u1.Function = reinterpret_cast<ULONG_PTR>(&SHGetKnownFolderPathHook);
                    VirtualProtect(&iat->u1.Function, sizeof(ULONG_PTR), oldProt, &oldProt);
                    return g_origSHGetKnownFolderPath != nullptr;
                }
            }
            return false;
        }

        // ---- network isolation: each instance lives on its own loopback address, 127.0.0.N ----
        // That lets several instances use the same fixed ports (MCC's LAN discovery needs UDP 7551), keeps them off the
        // internet, and avoids Windows Firewall prompts, which only appear for sockets reachable from outside.

        uint32_t g_benchIp = 0; // network byte order
        NetSim::Line g_line;

        decltype(&bind) g_origBind = nullptr;
        decltype(&connect) g_origConnect = nullptr;
        decltype(&sendto) g_origSendTo = nullptr;
        decltype(&WSAConnect) g_origWSAConnect = nullptr;
        decltype(&WSASendTo) g_origWSASendTo = nullptr;

        static bool IsLoopback4(uint32_t ip) {
            return (ntohl(ip) >> 24) == 127;
        }

        // The address a socket gets when it asks for "any" or for a real network card.
        static int LocalAddress(SOCKET s, int family, u_short port, sockaddr_storage* out) {
            *out = {};
            if (family == AF_INET) {
                auto* a = reinterpret_cast<sockaddr_in*>(out);
                a->sin_family = AF_INET;
                a->sin_port = port;
                a->sin_addr.s_addr = g_benchIp;
                return sizeof(*a);
            }
            auto* a = reinterpret_cast<sockaddr_in6*>(out);
            a->sin6_family = AF_INET6;
            a->sin6_port = port;
            DWORD v6only = 1;
            int len = sizeof(v6only);
            getsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<char*>(&v6only), &len);
            if (v6only) {
                a->sin6_addr = in6addr_loopback;
            } else { // a dual-stack socket can take the IPv4 address in mapped form, ::ffff:127.0.0.N
                a->sin6_addr.u.Byte[10] = a->sin6_addr.u.Byte[11] = 0xFF;
                memcpy(&a->sin6_addr.u.Byte[12], &g_benchIp, 4);
            }
            return sizeof(*a);
        }

        static bool IsLocalTarget(const sockaddr* to) {
            if (to->sa_family == AF_INET) {
                uint32_t ip = reinterpret_cast<const sockaddr_in*>(to)->sin_addr.s_addr;
                return IsLoopback4(ip) || ip == INADDR_BROADCAST;
            }
            if (to->sa_family == AF_INET6) {
                const auto& a = reinterpret_cast<const sockaddr_in6*>(to)->sin6_addr;
                return IN6_IS_ADDR_LOOPBACK(&a) || (IN6_IS_ADDR_V4MAPPED(&a) && a.u.Byte[12] == 127);
            }
            return true;
        }

        static int WSAAPI BindHook(SOCKET s, const sockaddr* name, int len) {
            if (name && name->sa_family == AF_INET && len >= static_cast<int>(sizeof(sockaddr_in))) {
                auto* a = reinterpret_cast<const sockaddr_in*>(name);
                if (!IsLoopback4(a->sin_addr.s_addr)) {
                    sockaddr_storage local;
                    int n = LocalAddress(s, AF_INET, a->sin_port, &local);
                    return g_origBind(s, reinterpret_cast<sockaddr*>(&local), n);
                }
            } else if (name && name->sa_family == AF_INET6 && len >= static_cast<int>(sizeof(sockaddr_in6)) && !IsLocalTarget(name)) {
                sockaddr_storage local;
                int n = LocalAddress(s, AF_INET6, reinterpret_cast<const sockaddr_in6*>(name)->sin6_port, &local);
                return g_origBind(s, reinterpret_cast<sockaddr*>(&local), n);
            }
            return g_origBind(s, name, len);
        }

        // False = the target is outside this PC. Otherwise makes sure the socket sends from this instance's address.
        static bool PrepareSend(SOCKET s, const sockaddr* to) {
            if (!to) return true;
            if (!IsLocalTarget(to)) {
                WSASetLastError(WSAENETUNREACH);
                return false;
            }
            sockaddr_storage current;
            int len = sizeof(current);
            if ((to->sa_family == AF_INET || to->sa_family == AF_INET6) &&
                getsockname(s, reinterpret_cast<sockaddr*>(&current), &len) == SOCKET_ERROR && WSAGetLastError() == WSAEINVAL) {
                int n = LocalAddress(s, to->sa_family, 0, &current);
                g_origBind(s, reinterpret_cast<sockaddr*>(&current), n);
            }
            return true;
        }

        static int WSAAPI ConnectHook(SOCKET s, const sockaddr* to, int len) {
            return PrepareSend(s, to) ? g_origConnect(s, to, len) : SOCKET_ERROR;
        }

        static int WSAAPI SendToHook(SOCKET s, const char* buf, int n, int flags, const sockaddr* to, int len) {
            if (!PrepareSend(s, to)) return SOCKET_ERROR;
            ++g_line.counters.sent;
            if (n >= 0) g_line.counters.bytes += static_cast<uint64_t>(n) + 28;
            if (g_line.On() && to && buf && n > 0 && len > 0 && len <= static_cast<int>(sizeof(sockaddr_storage)) && NetSim::Line::IsDatagram(s)) {
                g_line.Queue(g_origSendTo, s, std::vector<char>(buf, buf + n), flags, to, len);
                return n;
            }
            return g_origSendTo(s, buf, n, flags, to, len);
        }

        static int WSAAPI WSAConnectHook(SOCKET s, const sockaddr* to, int len, LPWSABUF in, LPWSABUF out, LPQOS sqos, LPQOS gqos) {
            return PrepareSend(s, to) ? g_origWSAConnect(s, to, len, in, out, sqos, gqos) : SOCKET_ERROR;
        }

        static int WSAAPI WSASendToHook(SOCKET s, LPWSABUF bufs, DWORD count, LPDWORD sent, DWORD flags, const sockaddr* to, int len,
                                        LPWSAOVERLAPPED ov, LPWSAOVERLAPPED_COMPLETION_ROUTINE done) {
            if (!PrepareSend(s, to)) return SOCKET_ERROR;
            ++g_line.counters.sent;
            uint64_t total = 0;
            if (bufs) {
                for (DWORD i = 0; i < count; ++i) total += bufs[i].len;
            }
            g_line.counters.bytes += total + 28;
            if (g_line.On() && to && bufs && len > 0 && len <= static_cast<int>(sizeof(sockaddr_storage)) && NetSim::Line::IsDatagram(s)) {
                if (!ov && !done) {
                    std::vector<char> data;
                    for (DWORD i = 0; i < count; ++i) data.insert(data.end(), bufs[i].buf, bufs[i].buf + bufs[i].len);
                    if (sent) *sent = static_cast<DWORD>(data.size());
                    g_line.Queue(g_origSendTo, s, std::move(data), static_cast<int>(flags), to, len);
                    return 0;
                }
                ++g_line.counters.untouched;
            }
            return g_origWSASendTo(s, bufs, count, sent, flags, to, len, ov, done);
        }

        // Runs before the game's first instruction, so no socket can slip past.
        static bool IsolateNetwork() {
            wchar_t host[8] = {};
            DWORD len = GetEnvironmentVariableW(L"DR_BENCH_HOST", host, 8); // N of 127.0.0.N
            unsigned n = len > 0 && len < 8 ? wcstoul(host, nullptr, 10) : 0;
            if (n < 2 || n > 254) return false;
            g_benchIp = static_cast<uint32_t>(127u | (n << 24));

            HMODULE ws2 = GetModuleHandleW(L"ws2_32.dll");
            MH_STATUS mh = MH_Initialize();
            if (!ws2 || (mh != MH_OK && mh != MH_ERROR_ALREADY_INITIALIZED)) return false;

            const struct { const char* name; LPVOID hook; LPVOID* orig; } hooks[] = {
                { "bind", reinterpret_cast<LPVOID>(&BindHook), reinterpret_cast<LPVOID*>(&g_origBind) },
                { "connect", reinterpret_cast<LPVOID>(&ConnectHook), reinterpret_cast<LPVOID*>(&g_origConnect) },
                { "sendto", reinterpret_cast<LPVOID>(&SendToHook), reinterpret_cast<LPVOID*>(&g_origSendTo) },
                { "WSAConnect", reinterpret_cast<LPVOID>(&WSAConnectHook), reinterpret_cast<LPVOID*>(&g_origWSAConnect) },
                { "WSASendTo", reinterpret_cast<LPVOID>(&WSASendToHook), reinterpret_cast<LPVOID*>(&g_origWSASendTo) },
            };
            for (const auto& h : hooks) {
                auto target = reinterpret_cast<LPVOID>(GetProcAddress(ws2, h.name));
                if (!target || MH_CreateHook(target, h.hook, h.orig) != MH_OK || MH_EnableHook(target) != MH_OK) return false;
            }
            return true;
        }

        static std::string JsonEscape(const char* s, size_t maxLen) {
            std::string out;
            out.reserve(maxLen + 4);
            for (size_t i = 0; i < maxLen && s[i] != '\0'; ++i) {
                unsigned char c = static_cast<unsigned char>(s[i]);
                if (c == '"') out += "\\\"";
                else if (c == '\\') out += "\\\\";
                else if (c < 0x20) {
                    char esc[8];
                    std::snprintf(esc, sizeof(esc), "\\u%04x", c);
                    out += esc;
                } else {
                    out.push_back(static_cast<char>(c));
                }
            }
            return out;
        }

        static void ResolveHaloNetworkExports() {
            if (g_memberFirst && g_memberNext && g_memberXuid) return;
            HMODULE mod = GetModuleHandleW(L"halonetworklayer_ship.dll");
            if (!mod) return;
            g_memberFirst = reinterpret_cast<MemberFirstFn>(GetProcAddress(mod, MAKEINTRESOURCEA(184)));
            g_memberNext = reinterpret_cast<MemberNextFn>(GetProcAddress(mod, MAKEINTRESOURCEA(194)));
            g_memberXuid = reinterpret_cast<MemberXuidFn>(GetProcAddress(mod, MAKEINTRESOURCEA(204)));
        }

        static void* GetParty() {
            return *reinterpret_cast<void**>(g_base + kRvaPartyPtr);
        }

        static bool IsSquadReady() {
            return *reinterpret_cast<uint8_t*>(g_base + kRvaSquadGate) != 0;
        }

        static int GetMode(void* party) {
            if (!party) return -1;
            return *reinterpret_cast<int*>(static_cast<uint8_t*>(party) + kPartyModeOffset);
        }

        static std::vector<uint64_t> EnumerateMembers() {
            std::vector<uint64_t> out;
            if (!IsSquadReady()) return out;
            ResolveHaloNetworkExports();
            if (!g_memberFirst || !g_memberNext || !g_memberXuid) return out;

            int it[2] = { -1, -1 };
            void* entry = g_memberFirst(it);
            while (entry && out.size() < kMaxMembers) {
                out.push_back(g_memberXuid(it));
                entry = g_memberNext(it);
            }
            return out;
        }

        struct LanMember {
            uint64_t xuid;
            std::string name;
        };

        struct LanEntry {
            uint64_t session;
            std::vector<LanMember> members;
        };

        static std::vector<LanEntry> ReadLanTable() {
            std::vector<LanEntry> out;
            if (!g_getLanNet) return out;
            void* net = g_getLanNet();
            if (!net) return out;

            auto* p = static_cast<uint8_t*>(net);
            auto* begin = *reinterpret_cast<uint8_t**>(p + 32);
            auto* end = *reinterpret_cast<uint8_t**>(p + 40);
            if (!begin || !end || end < begin) return out;

            size_t span = static_cast<size_t>(end - begin);
            if (span % kLanStride != 0) return out;
            size_t count = span / kLanStride;
            if (count > kMaxLanEntries) count = kMaxLanEntries;

            for (size_t i = 0; i < count; ++i) {
                uint8_t* entry = begin + i * kLanStride;
                int memberCount = *reinterpret_cast<int*>(entry + 136);
                if (memberCount < 0) memberCount = 0;
                if (memberCount > 8) memberCount = 8;

                LanEntry le;
                le.session = *reinterpret_cast<uint64_t*>(entry + 144);
                for (int k = 0; k < memberCount; ++k) {
                    LanMember m;
                    m.xuid = *reinterpret_cast<uint64_t*>(entry + 8 + 32 * k);
                    m.name = JsonEscape(reinterpret_cast<const char*>(entry + 16 + 32 * k), 16);
                    le.members.push_back(std::move(m));
                }
                out.push_back(std::move(le));
            }
            return out;
        }

        static std::string HandleState() {
            void* party = GetParty();
            uint64_t xuid = party && g_getLocalXuid ? g_getLocalXuid(party) : 0;
            int mode = GetMode(party);
            bool ready = IsSquadReady();
            int lifecycle = ready ? *reinterpret_cast<int*>(g_base + kRvaLifecycle) : -1;
            int squad = ready ? *reinterpret_cast<int*>(g_base + kRvaSquadBase + 32) : -1;
            uint64_t session = ready ? *reinterpret_cast<uint64_t*>(g_base + kRvaSquadBase + 40) : 0;
            auto members = EnumerateMembers();
            auto lan = ReadLanTable();
            bool ingame = g_mccReady ? MCC::IsInGame() : false;

            std::string json;
            json.reserve(512);
            json += "{\"ok\":true,\"pid\":";
            json += std::to_string(GetCurrentProcessId());
            json += ",\"xuid\":\"";
            json += std::to_string(xuid);
            json += "\",\"mode\":";
            json += std::to_string(mode);
            json += ",\"lifecycle\":";
            json += std::to_string(lifecycle);
            json += ",\"squad\":";
            json += std::to_string(squad);
            json += ",\"session\":\"";
            json += std::to_string(session);
            json += "\",\"members\":[";
            for (size_t i = 0; i < members.size(); ++i) {
                if (i) json += ',';
                json += '"';
                json += std::to_string(members[i]);
                json += '"';
            }
            json += "],\"lan\":[";
            for (size_t i = 0; i < lan.size(); ++i) {
                if (i) json += ',';
                json += "{\"session\":\"";
                json += std::to_string(lan[i].session);
                json += "\",\"members\":[";
                for (size_t k = 0; k < lan[i].members.size(); ++k) {
                    if (k) json += ',';
                    json += "{\"xuid\":\"";
                    json += std::to_string(lan[i].members[k].xuid);
                    json += "\",\"name\":\"";
                    json += lan[i].members[k].name;
                    json += "\"}";
                }
                json += "]}";
            }
            json += "],\"ingame\":";
            json += ingame ? "true" : "false";
            json += '}';
            return json;
        }

        static bool ParseU64(const std::string& s, uint64_t* out) {
            if (s.empty()) return false;
            uint64_t val = 0;
            for (char c : s) {
                if (c < '0' || c > '9') return false;
                uint64_t next = val * 10 + static_cast<uint64_t>(c - '0');
                if (next < val) return false;
                val = next;
            }
            *out = val;
            return true;
        }

        static bool ParseI64(const std::string& s, int64_t* out) {
            if (s.empty()) return false;
            char* end = nullptr;
            long long val = std::strtoll(s.c_str(), &end, 10);
            if (!end || *end != '\0') return false;
            *out = static_cast<int64_t>(val);
            return true;
        }

        static int64_t Clamp(int64_t v, int64_t lo, int64_t hi) {
            if (v < lo) return lo;
            if (v > hi) return hi;
            return v;
        }

        static std::vector<std::string> SplitTokens(const std::string& line) {
            std::vector<std::string> out;
            size_t i = 0;
            while (i < line.size()) {
                while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
                if (i >= line.size()) break;
                size_t start = i;
                while (i < line.size() && line[i] != ' ' && line[i] != '\t') ++i;
                out.push_back(line.substr(start, i - start));
            }
            return out;
        }

        static std::string HandleLan() {
            g_setMode(1);
            int mode = GetMode(GetParty());
            return "{\"ok\":true,\"mode\":" + std::to_string(mode) + "}";
        }

        static std::string HandleJoin(const std::vector<std::string>& args) {
            uint64_t targetXuid = 0;
            bool hasXuid = false;
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i].rfind("xuid=", 0) == 0) {
                    hasXuid = ParseU64(args[i].substr(5), &targetXuid);
                }
            }
            if (!hasXuid) return "{\"ok\":false,\"error\":\"unknown_player\"}";

            void* party = GetParty();
            if (!party || GetMode(party) != 1) return "{\"ok\":false,\"error\":\"not_lan\"}";

            if (!IsSquadReady()) return "{\"ok\":false,\"error\":\"not_ready\"}";
            int lifecycle = *reinterpret_cast<int*>(g_base + kRvaLifecycle);
            int squad = *reinterpret_cast<int*>(g_base + kRvaSquadBase + 32);
            bool lifecycleOk = (lifecycle == 0 || lifecycle == 2);
            bool squadOk = (squad == 0 || squad == 6 || squad == 8 || squad == 12);
            if (!lifecycleOk || !squadOk) return "{\"ok\":false,\"error\":\"not_ready\"}";

            if (EnumerateMembers().size() > 1) return "{\"ok\":false,\"error\":\"already_in_squad\"}";

            bool found = false;
            auto lan = ReadLanTable();
            for (const auto& entry : lan) {
                for (const auto& m : entry.members) {
                    if (m.xuid == targetXuid) {
                        found = true;
                        break;
                    }
                }
                if (found) break;
            }
            if (!found) return "{\"ok\":false,\"error\":\"unknown_player\"}";

            g_joinPlayer(party, targetXuid);
            return "{\"ok\":true}";
        }

        static WORD ButtonMask(const std::string& name) {
            const char* s = name.c_str();
            if (AsciiEqI(s, "A")) return XINPUT_GAMEPAD_A;
            if (AsciiEqI(s, "B")) return XINPUT_GAMEPAD_B;
            if (AsciiEqI(s, "X")) return XINPUT_GAMEPAD_X;
            if (AsciiEqI(s, "Y")) return XINPUT_GAMEPAD_Y;
            if (AsciiEqI(s, "UP")) return XINPUT_GAMEPAD_DPAD_UP;
            if (AsciiEqI(s, "DOWN")) return XINPUT_GAMEPAD_DPAD_DOWN;
            if (AsciiEqI(s, "LEFT")) return XINPUT_GAMEPAD_DPAD_LEFT;
            if (AsciiEqI(s, "RIGHT")) return XINPUT_GAMEPAD_DPAD_RIGHT;
            if (AsciiEqI(s, "START")) return XINPUT_GAMEPAD_START;
            if (AsciiEqI(s, "BACK")) return XINPUT_GAMEPAD_BACK;
            if (AsciiEqI(s, "LB")) return XINPUT_GAMEPAD_LEFT_SHOULDER;
            if (AsciiEqI(s, "RB")) return XINPUT_GAMEPAD_RIGHT_SHOULDER;
            if (AsciiEqI(s, "LS")) return XINPUT_GAMEPAD_LEFT_THUMB;
            if (AsciiEqI(s, "RS")) return XINPUT_GAMEPAD_RIGHT_THUMB;
            return 0;
        }

        static std::string HandlePad(const std::vector<std::string>& args) {
            XINPUT_GAMEPAD pad = {};
            int64_t ms = 100, user = 0;

            for (size_t i = 1; i < args.size(); ++i) {
                const auto& tok = args[i];
                size_t eq = tok.find('=');
                if (eq == std::string::npos) continue;
                std::string key = tok.substr(0, eq);
                std::string val = tok.substr(eq + 1);

                if (AsciiEqI(key.c_str(), "buttons")) {
                    size_t pos = 0;
                    while (pos < val.size()) {
                        size_t comma = val.find(',', pos);
                        std::string b = (comma == std::string::npos) ? val.substr(pos) : val.substr(pos, comma - pos);
                        WORD mask = ButtonMask(b);
                        if (!mask) return "{\"ok\":false,\"error\":\"unknown_button\"}";
                        pad.wButtons |= mask;
                        if (comma == std::string::npos) break;
                        pos = comma + 1;
                    }
                } else {
                    int64_t n = 0;
                    if (!ParseI64(val, &n)) continue;
                    if (AsciiEqI(key.c_str(), "user")) user = n;
                    else if (AsciiEqI(key.c_str(), "ms")) ms = Clamp(n, 0, 10000);
                    else if (AsciiEqI(key.c_str(), "lx")) pad.sThumbLX = static_cast<SHORT>(Clamp(n, -32767, 32767));
                    else if (AsciiEqI(key.c_str(), "ly")) pad.sThumbLY = static_cast<SHORT>(Clamp(n, -32767, 32767));
                    else if (AsciiEqI(key.c_str(), "rx")) pad.sThumbRX = static_cast<SHORT>(Clamp(n, -32767, 32767));
                    else if (AsciiEqI(key.c_str(), "ry")) pad.sThumbRY = static_cast<SHORT>(Clamp(n, -32767, 32767));
                    else if (AsciiEqI(key.c_str(), "lt")) pad.bLeftTrigger = static_cast<BYTE>(Clamp(n, 0, 255));
                    else if (AsciiEqI(key.c_str(), "rt")) pad.bRightTrigger = static_cast<BYTE>(Clamp(n, 0, 255));
                }
            }

            {
                std::lock_guard<std::mutex> lock(g_padMutex);
                if (user < 0 || user >= g_padCount) return "{\"ok\":false,\"error\":\"no_such_pad\"}";
                g_pads[user].state = pad;
                g_pads[user].until = GetTickCount64() + static_cast<ULONGLONG>(ms);
                g_pads[user].held = true;
                ++g_pads[user].packet;
            }
            return "{\"ok\":true}";
        }

        // coop [count=N] : Halo 1 online co-op override (0 = automatic, 2 = off, 3 or 4).
        static std::string HandleCoop(const std::vector<std::string>& args) {
            int64_t count = MCC::Online::Halo1Override();
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i].rfind("count=", 0) != 0 || !ParseI64(args[i].substr(6), &count))
                    return "{\"ok\":false,\"error\":\"bad_argument\"}";
            }
            if (args.size() > 1) {
                if (!MCC::Online::SetHalo1Override(static_cast<int>(Clamp(count, -9, 9))))
                    return "{\"ok\":false,\"error\":\"refused\"}";
            }
            return "{\"ok\":true,\"count\":" + std::to_string(MCC::Online::Halo1Override()) + "}";
        }

        // split [count=N] : local players on this copy, each with a virtual pad of its own, as the Splitscreen window sets them.
        static std::string HandleSplit(const std::vector<std::string>& args) {
            std::lock_guard<std::recursive_mutex> settings(AlphaRing::MenuSettings::Mutex());
            auto& state = AlphaRing::MenuSettings::State();
            if (args.size() > 1) {
                int64_t count = 0;
                if (args.size() != 2 || args[1].rfind("count=", 0) != 0 || !ParseI64(args[1].substr(6), &count) || count < 1 || count > 4)
                    return "{\"ok\":false,\"error\":\"bad_argument\"}";
                if (MCC::IsInGame()) return "{\"ok\":false,\"error\":\"in_game\"}";
                {
                    std::lock_guard<std::mutex> lock(g_padMutex);
                    g_padCount = static_cast<int>(count);
                }
                state.playerCount = static_cast<int>(count);
                state.useKM = false;
                for (int i = 0; i < 4; ++i) {
                    state.controllerIndex[i] = i;
                    AlphaRing::MenuSettings::ApplyPlayerControls(i);
                }
                AlphaRing::MenuSettings::ApplySplitscreen(true);
                AlphaRing::Input::RequestPadRescan();
                // MCC makes its input devices when Windows announces a controller, which never happens here: its own routine for that.
                auto* devices = DeviceManager();
                for (int i = 0; devices && i < count; ++i)
                    if (!devices->p_input_device[i]) devices->table->add_new_device(devices, i);
            }
            int pads = 0;
            for (int i = 0; DeviceManager() && i < 4; ++i)
                if (DeviceManager()->p_input_device[i]) pads |= 1 << i;
            return "{\"ok\":true,\"count\":" + std::to_string(state.playerCount) + ",\"pads\":" + std::to_string(pads) + "}";
        }

        // engine exit|restart|checkpoint : what the pause menu offers. The menu itself does not open on the hidden desktop.
        static std::string HandleEngine(const std::vector<std::string>& args) {
            CGameEngine* engine = g_ppGameEngine ? GameEngine() : nullptr;
            if (!engine || !engine->table) return "{\"ok\":false,\"error\":\"not_in_game\"}";
            const std::string what = args.size() == 2 ? args[1] : "";
            if (what == "exit") engine->exit();
            else if (what == "restart") engine->restart();
            else if (what == "checkpoint") engine->load_checkpoint();
            else return "{\"ok\":false,\"error\":\"bad_argument\"}";
            return "{\"ok\":true}";
        }

        // net [delay=75] [jitter=20] [loss=2] [up=1000] [buffer=200] : makes this copy's outgoing UDP traffic late (ms, one way), lossy (percent), and upload-limited (kbit/s, ms). Without arguments: how it stands.
        static std::string HandleNet(const std::vector<std::string>& args) {
            if (args.size() > 1) {
                NetSim::Settings want;
                for (size_t i = 1; i < args.size(); ++i) {
                    const size_t eq = args[i].find('=');
                    const std::string key = args[i].substr(0, eq);
                    const double value = eq == std::string::npos ? -1 : std::atof(args[i].c_str() + eq + 1);
                    if (eq == std::string::npos || value < 0) return "{\"ok\":false,\"error\":\"bad_argument\"}";
                    if (key == "delay" && value <= 2000) want.delay = static_cast<int>(value);
                    else if (key == "jitter" && value <= 2000) want.jitter = static_cast<int>(value);
                    else if (key == "loss" && value <= 100) want.loss = value;
                    else if (key == "up" && value <= 1000000) want.up = static_cast<int>(value);
                    else if (key == "buffer" && value >= 1 && value <= 5000) want.buffer = static_cast<int>(value);
                    else return "{\"ok\":false,\"error\":\"bad_argument\"}";
                }
                g_line.Set(want);
            }
            const auto now = g_line.Get();
            char text[512];
            std::snprintf(text, sizeof(text),
                          "{\"ok\":true,\"delay\":%d,\"jitter\":%d,\"loss\":%.1f,\"up\":%d,\"buffer\":%d,\"sent\":%llu,\"delayed\":%llu,\"dropped\":%llu,\"full\":%llu,\"bytes\":%llu,\"untouched\":%llu}",
                          now.delay, now.jitter, now.loss, now.up, now.buffer,
                          (unsigned long long)g_line.counters.sent, (unsigned long long)g_line.counters.delayed,
                          (unsigned long long)g_line.counters.dropped, (unsigned long long)g_line.counters.full,
                          (unsigned long long)g_line.counters.bytes, (unsigned long long)g_line.counters.untouched);
            return text;
        }

        // hs <script> : runs one script line in the current Halo CE mission.
        static std::string HandleScript(const std::string& line) {
            CGameEngine* engine = g_ppGameEngine ? GameEngine() : nullptr;
            if (!engine || !engine->table || !MCC::IsInGame()) return "{\"ok\":false,\"error\":\"not_in_game\"}";
            const size_t space = line.find_first_of(" \t", line.find("hs"));
            const size_t start = space == std::string::npos ? space : line.find_first_not_of(" \t", space);
            if (start == std::string::npos) return "{\"ok\":false,\"error\":\"bad_argument\"}";
            engine->execute_command("HS: %s", line.c_str() + start);
            return "{\"ok\":true}";
        }

        // h1 : what Halo 1's simulation holds right now. A rising tick means the world moves.
        static std::string HandleHalo1() {
            HMODULE module = nullptr;
            if (!GetModuleHandleExW(0, L"halo1.dll", &module)) return "{\"ok\":true,\"loaded\":false}";
            const auto base = reinterpret_cast<uintptr_t>(module);
            auto reader = [](uintptr_t address, void* output, size_t size) {
                SIZE_T done = 0;
                return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address), output, size, &done) && done == size;
            };
            const auto snap = MCC::Online::Halo1Probe::Capture(base, reader);
            uintptr_t time = 0;
            int32_t tick = -1, role = -1;
            uint16_t count = 0;
            if (reader(base + 0x2E9FD68, &time, sizeof(time)) && time) reader(time + 12, &tick, sizeof(tick));
            reader(base + 0x1B7B4AC, &role, sizeof(role));
            reader(base + 0x1B7B910, &count, sizeof(count));
            std::string json = "{\"ok\":true,\"loaded\":true,\"tick\":" + std::to_string(tick) +
                ",\"count\":" + std::to_string(count) + ",\"role\":" + std::to_string(role) +
                ",\"players\":" + std::to_string(snap.players) + ",\"bipeds\":" + std::to_string(snap.player_bipeds) +
                ",\"locals\":" + std::to_string(snap.locals) + ",\"owned\":[";
            for (int i = 0; i < 4; ++i) // the player number behind each local slot
                json += (i ? "," : "") + std::to_string(snap.local_players[i] == -1 ? -1 : snap.local_players[i] & 0xFFFF);
            json += "],\"pos\":[";
            for (unsigned i = 0; i < 16; ++i) {
                float p[3] = {};
                char text[96] = "null";
                if (MCC::Online::Halo1Probe::PlayerPosition(base, reader, i, p))
                    std::snprintf(text, sizeof(text), "[%.3f,%.3f,%.3f]", p[0], p[1], p[2]);
                if (i) json += ',';
                json += text;
            }
            // The same in world space: `pos` of somebody in a vehicle is relative to it.
            json += "],\"at\":[";
            MCC::Online::Halo1Probe::Array players;
            const bool have = MCC::Online::Halo1Probe::ReadArray(reader, base + 0x1C40480, 16, 3104, players);
            for (unsigned i = 0; i < 16; ++i) {
                uint16_t salt = 0;
                int32_t unit = -1;
                char text[96] = "null";
                float body[3]; // while a level loads a player can have a body that is gone, and asking the game for it crashes it
                if (have && MCC::Online::Halo1Probe::PlayerPosition(base, reader, i, body) && reader(players.entry(i), &salt, 2) && salt && reader(players.entry(i) + 100, &unit, 4) && unit != -1 &&
                    AlphaRing::Found({OFFSET_HALO1_PF_OBJECT_GET_ORIGIN})) {
                    float p[3] = {};
                    reinterpret_cast<void(__fastcall*)(int, float*)>(base + OFFSET_HALO1_PF_OBJECT_GET_ORIGIN)(unit, p);
                    std::snprintf(text, sizeof(text), "[%.2f,%.2f,%.2f]", p[0], p[1], p[2]);
                }
                if (i) json += ',';
                json += text;
            }
            json += ']';
            // Co-op link: this machine's engine client id (0 = host), the host's one tick partner, ticks sent or received.
            int32_t partner = -1, ticks = -1, next = -1, queue = -1;
            uint64_t host_id = 0;
            reader(base + 0x1BE96FC, &partner, 4); reader(base + 0x1BA39F8, &ticks, 4);
            reader(base + 0x1B7AA70, &next, 4); reader(base + 0x1BA39E0, &queue, 4);
            reader(base + 0x1BE9700, &host_id, 8);
            const auto link = Halo1::Entry::Online::GetStatus();
            char text[512];
            std::snprintf(text, sizeof(text),
                          ",\"client\":%d,\"partner\":%d,\"ticks\":%d,\"next\":%d,\"queue\":%d,\"hostid\":\"%llx\""
                          ",\"link\":{\"active\":%s,\"started\":%s,\"end\":%d,\"next\":%d,\"waiting\":%d,\"desync\":%d,\"players\":%d,\"ready\":%d,\"machines\":%d,\"locals\":%d,\"repairs\":%d,\"holding\":%d,\"resume\":%d}}",
                          link.client, partner, ticks, next, queue, static_cast<unsigned long long>(host_id),
                          link.active ? "true" : "false", link.started ? "true" : "false",
                          link.end, link.next, link.waiting, link.desync_tick, link.players, link.ready,
                          link.machines, link.locals, link.repairs, link.holding ? 1 : 0, link.resume);
            FreeLibrary(module);
            return json + text;
        }

        static std::string ExecuteOnGameThread(const std::string& line) {
            auto args = SplitTokens(line);
            if (args.empty()) return "{\"ok\":false,\"error\":\"unknown_command\"}";

            if (args[0] == "state") return HandleState();
            if (args[0] == "lan") return HandleLan();
            if (args[0] == "join") return HandleJoin(args);
            if (args[0] == "pad") return HandlePad(args);
            if (args[0] == "coop") return HandleCoop(args);
            if (args[0] == "split") return HandleSplit(args);
            if (args[0] == "h1") return HandleHalo1();
            if (args[0] == "engine") return HandleEngine(args);
            if (args[0] == "hs") return HandleScript(line);
            if (args[0] == "net") return HandleNet(args);
            return "{\"ok\":false,\"error\":\"unknown_command\"}";
        }

        static __int64 __fastcall UpdateHook() {
            __int64 ret = g_origUpdate();

            static bool mutexClosed = false;
            if (!mutexClosed) {
                mutexClosed = true;
                auto* pHandle = reinterpret_cast<HANDLE*>(g_base + kRvaMutexHandle);
                if (*pHandle != nullptr) {
                    CloseHandle(*pHandle);
                    *pHandle = nullptr;
                }
            }

            std::shared_ptr<PendingCmd> cmd;
            {
                std::lock_guard<std::mutex> lock(g_cmdMutex);
                if (g_pendingCmd) {
                    cmd = g_pendingCmd;
                    g_pendingCmd.reset();
                }
            }

            if (cmd) {
                bool cancelled = false;
                {
                    std::lock_guard<std::mutex> lock(cmd->mtx);
                    cancelled = cmd->cancelled;
                }
                if (!cancelled) {
                    std::string reply = ExecuteOnGameThread(cmd->line);
                    std::lock_guard<std::mutex> lock(cmd->mtx);
                    if (!cmd->cancelled) {
                        cmd->reply = std::move(reply);
                        cmd->done = true;
                        cmd->cv.notify_one();
                    }
                }
            }

            return ret;
        }

        static std::string DispatchCommand(const std::string& line) {
            auto cmd = std::make_shared<PendingCmd>();
            cmd->line = line;

            {
                std::lock_guard<std::mutex> lock(g_cmdMutex);
                g_pendingCmd = cmd;
            }

            std::string reply;
            bool timedOut = false;
            {
                std::unique_lock<std::mutex> lock(cmd->mtx);
                if (cmd->cv.wait_for(lock, std::chrono::seconds(5), [&] { return cmd->done; })) {
                    reply = std::move(cmd->reply);
                } else {
                    cmd->cancelled = true;
                    timedOut = true;
                }
            }

            if (timedOut) {
                std::lock_guard<std::mutex> lock(g_cmdMutex);
                if (g_pendingCmd == cmd) g_pendingCmd.reset();
                reply = "{\"ok\":false,\"error\":\"timeout\"}";
            }

            LOG_INFO("[BENCH] cmd='{}' reply='{}'", line, reply);
            return reply;
        }

        static bool SendAll(SOCKET s, const char* data, size_t len) {
            size_t sent = 0;
            while (sent < len) {
                int n = send(s, data + sent, static_cast<int>(len - sent), 0);
                if (n <= 0) return false;
                sent += static_cast<size_t>(n);
            }
            return true;
        }

        static void HandleClient(SOCKET client) {
            std::string buf;
            buf.reserve(kMaxLineBytes + 16);
            bool tooLong = false;

            char ch = 0;
            while (recv(client, &ch, 1, 0) == 1) {
                if (ch == '\r') continue;
                if (ch == '\n') {
                    std::string reply;
                    if (tooLong) {
                        reply = "{\"ok\":false,\"error\":\"line_too_long\"}";
                        LOG_INFO("[BENCH] cmd=<too_long> reply='{}'", reply);
                    } else {
                        reply = DispatchCommand(buf);
                    }
                    reply.push_back('\n');
                    if (!SendAll(client, reply.data(), reply.size())) break;
                    buf.clear();
                    tooLong = false;
                    continue;
                }
                if (!tooLong) {
                    if (buf.size() >= kMaxLineBytes) {
                        tooLong = true;
                        buf.clear();
                    } else {
                        buf.push_back(ch);
                    }
                }
            }
            closesocket(client);
        }

        // Bench instances must not shake the owner's controller.
        static DWORD WINAPI XInputSetStateHook(DWORD, XINPUT_VIBRATION*) {
            return ERROR_SUCCESS;
        }

        // Mutes this process only, as the Windows volume mixer would. Windows remembers it per exe path, and the bench has its own.
        static void MuteProcess() {
            if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return;
            IMMDeviceEnumerator* devices = nullptr;
            IMMDevice* device = nullptr;
            IAudioSessionManager* sessions = nullptr;
            ISimpleAudioVolume* volume = nullptr;
            HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices));
            if (SUCCEEDED(hr)) hr = devices->GetDefaultAudioEndpoint(eRender, eConsole, &device);
            if (SUCCEEDED(hr)) hr = device->Activate(__uuidof(IAudioSessionManager), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&sessions));
            if (SUCCEEDED(hr)) hr = sessions->GetSimpleAudioVolume(nullptr, 0, &volume);
            if (SUCCEEDED(hr)) hr = volume->SetMute(TRUE, nullptr);
            LOG_INFO("[BENCH] mute: 0x{:X}", static_cast<unsigned>(hr));
            if (volume) volume->Release();
            if (sessions) sessions->Release();
            if (device) device->Release();
            if (devices) devices->Release();
            CoUninitialize();
        }

        static void ServerThread() {
            MuteProcess();
            WSADATA wsa = {};
            if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
                LOG_ERROR("[BENCH] WSAStartup failed");
                return;
            }

            SOCKET srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (srv == INVALID_SOCKET) {
                LOG_ERROR("[BENCH] socket failed: {}", WSAGetLastError());
                WSACleanup();
                return;
            }

            BOOL exclusive = TRUE;
            setsockopt(srv, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));

            sockaddr_in addr = {};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            addr.sin_port = htons(g_port);

            if (bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
                LOG_ERROR("[BENCH] bind 127.0.0.1:{} failed: {}", g_port, WSAGetLastError());
                closesocket(srv);
                WSACleanup();
                return;
            }

            if (listen(srv, 1) == SOCKET_ERROR) {
                LOG_ERROR("[BENCH] listen failed: {}", WSAGetLastError());
                closesocket(srv);
                WSACleanup();
                return;
            }

            LOG_INFO("[BENCH] listening on 127.0.0.1:{}", g_port);
            for (;;) {
                SOCKET client = accept(srv, nullptr, nullptr);
                if (client == INVALID_SOCKET) break;
                HandleClient(client);
            }

            closesocket(srv);
            WSACleanup();
        }
    }

    bool Enabled() {
        return g_enabled;
    }

    void AttachEarly() {
        wchar_t portBuf[32] = {};
        DWORD portLen = GetEnvironmentVariableW(L"DR_BENCH_PORT", portBuf, 32);
        if (portLen == 0 || portLen >= 32) return;
        if (!ParsePort(portBuf, &g_port)) return;

        g_enabled = true;

        DWORD profLen = GetEnvironmentVariableW(L"USERPROFILE", g_userProfile, 1024);
        if (profLen == 0 || profLen >= 1024) {
            TerminateProcess(GetCurrentProcess(), kEarlyFailCode);
        }
        while (profLen > 0 && (g_userProfile[profLen - 1] == L'\\' || g_userProfile[profLen - 1] == L'/')) {
            g_userProfile[--profLen] = L'\0';
        }
        if (profLen == 0 || !PatchKnownFolderIAT() || !IsolateNetwork()) {
            TerminateProcess(GetCurrentProcess(), kEarlyFailCode);
        }
    }

    bool Initialize() {
        if (!g_enabled) return true;

        g_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        if (!g_base) {
            LOG_ERROR("[BENCH] GetModuleHandleW(nullptr) failed");
            return false;
        }

        for (const auto& check : kPrologues) {
            const auto* actual = reinterpret_cast<const uint8_t*>(g_base + check.rva);
            if (memcmp(actual, check.bytes, sizeof(check.bytes)) != 0) {
                LOG_ERROR("[BENCH] prologue mismatch at RVA 0x{:X}", check.rva);
                return false;
            }
        }

        g_joinPlayer = reinterpret_cast<JoinPlayerFn>(g_base + kRvaJoinPlayer);
        g_setMode = reinterpret_cast<SetModeFn>(g_base + kRvaSetMode);
        g_getLocalXuid = reinterpret_cast<LocalXuidFn>(g_base + kRvaLocalXuid);
        g_getLanNet = reinterpret_cast<LanNetFn>(g_base + kRvaLanNet);
        g_mccReady = true;

        MH_STATUS mh = MH_Initialize();
        if (mh != MH_OK && mh != MH_ERROR_ALREADY_INITIALIZED) {
            LOG_ERROR("[BENCH] MH_Initialize failed: {}", static_cast<int>(mh));
            return false;
        }

        auto target = reinterpret_cast<LPVOID>(g_base + kRvaUpdateHook);
        if (MH_CreateHook(target, &UpdateHook, reinterpret_cast<LPVOID*>(&g_origUpdate)) != MH_OK ||
            MH_EnableHook(target) != MH_OK) {
            LOG_ERROR("[BENCH] failed to hook 0x{:X}", kRvaUpdateHook);
            return false;
        }

        if (HMODULE xinput = GetModuleHandleW(L"XINPUT1_3.dll")) {
            if (auto setState = reinterpret_cast<LPVOID>(GetProcAddress(xinput, "XInputSetState"))) {
                if (MH_CreateHook(setState, &XInputSetStateHook, nullptr) == MH_OK) MH_EnableHook(setState);
            }
        }

        std::thread(ServerThread).detach();
        return true;
    }

    DWORD WINAPI GetPadState(DWORD user, XINPUT_STATE* state) noexcept {
        if (!g_enabled || !state) return ERROR_DEVICE_NOT_CONNECTED;
        std::lock_guard<std::mutex> lock(g_padMutex);
        if (user >= static_cast<DWORD>(g_padCount)) return ERROR_DEVICE_NOT_CONNECTED;
        ZeroMemory(state, sizeof(*state));

        Pad& pad = g_pads[user];
        if (pad.held && GetTickCount64() >= pad.until) {
            pad.held = false;
            ++pad.packet; // the release is a new state too
        }
        state->dwPacketNumber = pad.packet;
        if (pad.held) state->Gamepad = pad.state;
        return ERROR_SUCCESS;
    }
}
