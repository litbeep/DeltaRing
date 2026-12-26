#include "Pack.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <compressapi.h>
#endif

namespace MCC::Online::Pack {
#ifdef _WIN32
    namespace {
        using FnCreateCompressor = BOOL(WINAPI*)(DWORD, PCOMPRESS_ALLOCATION_ROUTINES,
                                                 PCOMPRESSOR_HANDLE);
        using FnCompress = BOOL(WINAPI*)(COMPRESSOR_HANDLE, LPCVOID, SIZE_T, PVOID, SIZE_T,
                                         PSIZE_T);
        using FnCloseCompressor = BOOL(WINAPI*)(COMPRESSOR_HANDLE);
        using FnCreateDecompressor = BOOL(WINAPI*)(DWORD, PCOMPRESS_ALLOCATION_ROUTINES,
                                                   PDECOMPRESSOR_HANDLE);
        using FnDecompress = BOOL(WINAPI*)(DECOMPRESSOR_HANDLE, LPCVOID, SIZE_T, PVOID, SIZE_T,
                                           PSIZE_T);
        using FnCloseDecompressor = BOOL(WINAPI*)(DECOMPRESSOR_HANDLE);

        struct CabinetApi {
            HMODULE module = nullptr;
            FnCreateCompressor create_compressor = nullptr;
            FnCompress compress = nullptr;
            FnCloseCompressor close_compressor = nullptr;
            FnCreateDecompressor create_decompressor = nullptr;
            FnDecompress decompress = nullptr;
            FnCloseDecompressor close_decompressor = nullptr;
            bool loaded = false;

            CabinetApi() {
                module = LoadLibraryExW(L"cabinet.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
                if (!module)
                    return;
                create_compressor = reinterpret_cast<FnCreateCompressor>(
                    GetProcAddress(module, "CreateCompressor"));
                compress = reinterpret_cast<FnCompress>(GetProcAddress(module, "Compress"));
                close_compressor = reinterpret_cast<FnCloseCompressor>(
                    GetProcAddress(module, "CloseCompressor"));
                create_decompressor = reinterpret_cast<FnCreateDecompressor>(
                    GetProcAddress(module, "CreateDecompressor"));
                decompress = reinterpret_cast<FnDecompress>(GetProcAddress(module, "Decompress"));
                close_decompressor = reinterpret_cast<FnCloseDecompressor>(
                    GetProcAddress(module, "CloseDecompressor"));
                loaded = create_compressor && compress && close_compressor &&
                         create_decompressor && decompress && close_decompressor;
            }
        };

        const CabinetApi& GetApi() {
            static const CabinetApi api;
            return api;
        }
    }
#endif

    static inline uint64_t Mix64(uint64_t x) {
        x ^= x >> 30;
        x *= 0xbf58476d1ce4e5b9ULL;
        x ^= x >> 27;
        x *= 0x94d049bb133111ebULL;
        x ^= x >> 31;
        return x;
    }

    bool Available() {
#ifdef _WIN32
        return GetApi().loaded;
#else
        return false;
#endif
    }

    bool Pack(const void* data, size_t size, std::vector<uint8_t>& out) {
        out.clear();
#ifdef _WIN32
        const CabinetApi& api = GetApi();
        if (!api.loaded || !data || size == 0)
            return false;

        COMPRESSOR_HANDLE compressor = nullptr;
        if (!api.create_compressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &compressor))
            return false;

        SIZE_T needed = 0;
        BOOL probe = api.compress(compressor, data, size, nullptr, 0, &needed);
        if (probe || GetLastError() != ERROR_INSUFFICIENT_BUFFER || needed == 0) {
            api.close_compressor(compressor);
            return false;
        }

        out.resize(needed);
        SIZE_T written = 0;
        BOOL ok = api.compress(compressor, data, size, out.data(), out.size(), &written);
        api.close_compressor(compressor);
        if (!ok) {
            out.clear();
            return false;
        }
        out.resize(written);
        return true;
#else
        (void)data;
        (void)size;
        return false;
#endif
    }

    bool Unpack(const void* data, size_t size, void* out, size_t out_size) {
#ifdef _WIN32
        const CabinetApi& api = GetApi();
        if (!api.loaded || !data || size == 0 || !out || out_size == 0)
            return false;

        DECOMPRESSOR_HANDLE decompressor = nullptr;
        if (!api.create_decompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &decompressor))
            return false;

        SIZE_T written = 0;
        BOOL ok = api.decompress(decompressor, data, size, out, out_size, &written);
        api.close_decompressor(decompressor);
        return ok != FALSE && written == out_size;
#else
        (void)data;
        (void)size;
        (void)out;
        (void)out_size;
        return false;
#endif
    }

    uint64_t Hash(const void* data, size_t size) {
        uint64_t h = 0x9e3779b97f4a7c15ULL ^ (static_cast<uint64_t>(size) * 0xbf58476d1ce4e5b9ULL);
        if (!data || size == 0)
            return Mix64(h);

        const auto* p = static_cast<const uint8_t*>(data);
        size_t i = 0;
        for (; i + 8 <= size; i += 8) {
            uint64_t w = 0;
            std::memcpy(&w, p + i, 8);
            h = (h ^ w) * 0x100000001b3ULL;
        }
        if (i < size) {
            uint64_t tail = 0;
            std::memcpy(&tail, p + i, size - i);
            h = (h ^ tail) * 0x100000001b3ULL;
        }
        return Mix64(h);
    }
}
