#include "common/Signature.h"

#include <Windows.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <cstring>
#include <vector>

namespace DeltaRing {
    namespace {
        struct HashHandle {
            BCRYPT_ALG_HANDLE alg = nullptr;
            BCRYPT_HASH_HANDLE hash = nullptr;
            std::vector<uint8_t> object;

            ~HashHandle() {
                if (hash)
                    BCryptDestroyHash(hash);
                if (alg)
                    BCryptCloseAlgorithmProvider(alg, 0);
            }

            bool Init() noexcept {
                if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
                    return false;
                DWORD obj_len = 0;
                DWORD cb = 0;
                if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH,
                                      reinterpret_cast<PUCHAR>(&obj_len), sizeof(obj_len), &cb, 0) < 0) {
                    return false;
                }
                object.resize(obj_len);
                if (BCryptCreateHash(alg, &hash, object.data(), obj_len, nullptr, 0, 0) < 0)
                    return false;
                return true;
            }
        };

        int HexValLower(char c) noexcept {
            if (c >= '0' && c <= '9')
                return c - '0';
            if (c >= 'a' && c <= 'f')
                return 10 + (c - 'a');
            return -1;
        }
    }

    bool Sha256Bytes(const void* data, size_t size, uint8_t out[kSha256Size]) noexcept {
        if (!out || (!data && size > 0))
            return false;
        try {
            HashHandle h;
            if (!h.Init())
                return false;
            const auto* p = static_cast<const uint8_t*>(data);
            size_t remaining = size;
            while (remaining > 0) {
                const ULONG chunk = remaining > 0x10000000u ? 0x10000000u : static_cast<ULONG>(remaining);
                if (BCryptHashData(h.hash, const_cast<PUCHAR>(p), chunk, 0) < 0)
                    return false;
                p += chunk;
                remaining -= chunk;
            }
            return BCryptFinishHash(h.hash, out, static_cast<ULONG>(kSha256Size), 0) >= 0;
        } catch (...) {
            return false;
        }
    }

    bool Sha256File(const std::wstring& path, uint8_t out[kSha256Size], uint64_t* out_size) noexcept {
        if (!out || path.empty())
            return false;
        if (out_size)
            *out_size = 0;

        try {
            HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (file == INVALID_HANDLE_VALUE)
                return false;

            HashHandle h;
            if (!h.Init()) {
                CloseHandle(file);
                return false;
            }

            std::vector<uint8_t> buf(64 * 1024);
            uint64_t total = 0;
            bool ok = true;
            for (;;) {
                DWORD read = 0;
                if (!ReadFile(file, buf.data(), static_cast<DWORD>(buf.size()), &read, nullptr)) {
                    ok = false;
                    break;
                }
                if (read == 0)
                    break;
                if (BCryptHashData(h.hash, buf.data(), read, 0) < 0) {
                    ok = false;
                    break;
                }
                total += read;
            }

            CloseHandle(file);
            if (!ok)
                return false;
            if (BCryptFinishHash(h.hash, out, static_cast<ULONG>(kSha256Size), 0) < 0)
                return false;
            if (out_size)
                *out_size = total;
            return true;
        } catch (...) {
            return false;
        }
    }

    std::string HexEncode(const uint8_t* data, size_t size) noexcept {
        static constexpr char kHex[] = "0123456789abcdef";
        if (!data || size == 0)
            return {};
        try {
            std::string out;
            out.reserve(size * 2);
            for (size_t i = 0; i < size; ++i) {
                out.push_back(kHex[data[i] >> 4]);
                out.push_back(kHex[data[i] & 0x0F]);
            }
            return out;
        } catch (...) {
            return {};
        }
    }

    bool HexDecodeLower(std::string_view hex, uint8_t* out, size_t expected_bytes) noexcept {
        if (!out || hex.size() != expected_bytes * 2)
            return false;
        for (size_t i = 0; i < expected_bytes; ++i) {
            const int hi = HexValLower(hex[i * 2]);
            const int lo = HexValLower(hex[i * 2 + 1]);
            if (hi < 0 || lo < 0)
                return false;
            out[i] = static_cast<uint8_t>((hi << 4) | lo);
        }
        return true;
    }

    bool Base64DecodeStrict(std::string_view text, std::vector<uint8_t>& out) noexcept {
        out.clear();
        if (text.empty() || (text.size() % 4) != 0)
            return false;
        for (size_t i = 0; i < text.size(); ++i) {
            const char c = text[i];
            const bool is_b64 = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                                (c >= '0' && c <= '9') || c == '+' || c == '/' || c == '=';
            if (!is_b64)
                return false;
            if (c == '=' && i + 2 < text.size())
                return false;
        }

        try {
            DWORD out_len = 0;
            if (!CryptStringToBinaryA(text.data(), static_cast<DWORD>(text.size()),
                                      CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT,
                                      nullptr, &out_len, nullptr, nullptr)) {
                return false;
            }
            out.resize(out_len);
            if (!CryptStringToBinaryA(text.data(), static_cast<DWORD>(text.size()),
                                      CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT,
                                      out.data(), &out_len, nullptr, nullptr)) {
                out.clear();
                return false;
            }
            out.resize(out_len);

            // One spelling per value: the last letter has spare bits, and Windows also takes "=A" for "==".
            DWORD again_len = static_cast<DWORD>(text.size() + 1);
            std::string again(again_len, '\0');
            if (!CryptBinaryToStringA(out.data(), out_len, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
                                      again.data(), &again_len) ||
                std::string_view(again.data(), again_len) != text) {
                out.clear();
                return false;
            }
            return true;
        } catch (...) {
            out.clear();
            return false;
        }
    }

    bool VerifySignature(const uint8_t* message, size_t message_size,
                         const uint8_t signature[kSignatureSize],
                         const uint8_t public_key[kPublicKeySize]) noexcept {
        if (!signature || !public_key || (!message && message_size > 0))
            return false;
        if (IsZeroKey(public_key))
            return false;

        uint8_t digest[kSha256Size]{};
        if (!Sha256Bytes(message, message_size, digest))
            return false;

        BCRYPT_ALG_HANDLE alg = nullptr;
        BCRYPT_KEY_HANDLE key = nullptr;
        bool verified = false;

        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) >= 0) {
            uint8_t blob[sizeof(BCRYPT_ECCKEY_BLOB) + kPublicKeySize]{};
            auto* header = reinterpret_cast<BCRYPT_ECCKEY_BLOB*>(blob);
            header->dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
            header->cbKey = 32;
            std::memcpy(blob + sizeof(BCRYPT_ECCKEY_BLOB), public_key, kPublicKeySize);

            if (BCryptImportKeyPair(alg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key,
                                    blob, sizeof(blob), 0) >= 0) {
                const NTSTATUS status = BCryptVerifySignature(
                    key, nullptr, digest, static_cast<ULONG>(sizeof(digest)),
                    const_cast<PUCHAR>(signature), static_cast<ULONG>(kSignatureSize), 0);
                verified = (status >= 0);
            }
        }

        if (key)
            BCryptDestroyKey(key);
        if (alg)
            BCryptCloseAlgorithmProvider(alg, 0);
        return verified;
    }

    bool VerifySignature(const uint8_t* message, size_t message_size,
                         const uint8_t signature[kSignatureSize]) noexcept {
        return VerifySignature(message, message_size, signature, kPublicKey);
    }
}
