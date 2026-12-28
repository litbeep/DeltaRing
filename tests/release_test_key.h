#pragma once

// TEST ONLY. Never use this key pair for real releases.
// Public half is mirrored in release/common/PublicKey.h under DELTARING_TEST_UPDATE.

#include "common/PublicKey.h"
#include "common/Signature.h"
#include "common/Version.h"

#include <Windows.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace DeltaRingTest {
    inline constexpr uint8_t kTestPrivateKey[32] = {
        0x1D, 0xCC, 0x50, 0x0E, 0x90, 0x4E, 0x67, 0x03,
        0xA8, 0x8A, 0xCC, 0xA7, 0xC6, 0x8C, 0x12, 0xC3,
        0xD5, 0x80, 0xC8, 0x3C, 0x0A, 0x69, 0x1D, 0xF4,
        0xCD, 0xC8, 0xE9, 0x09, 0xBD, 0x7C, 0x38, 0x3F,
    };

    inline std::string Base64Encode(const uint8_t* data, size_t size) {
        DWORD out_len = 0;
        if (!CryptBinaryToStringA(data, static_cast<DWORD>(size),
                                  CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
                                  nullptr, &out_len)) {
            return {};
        }
        std::string out(out_len, '\0');
        if (!CryptBinaryToStringA(data, static_cast<DWORD>(size),
                                  CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
                                  out.data(), &out_len)) {
            return {};
        }
        while (!out.empty() && out.back() == '\0')
            out.pop_back();
        return out;
    }

    inline bool SignMessage(std::string_view message, uint8_t out_sig[DeltaRing::kSignatureSize]) {
        uint8_t digest[DeltaRing::kSha256Size]{};
        if (!DeltaRing::Sha256Bytes(message.data(), message.size(), digest))
            return false;

        BCRYPT_ALG_HANDLE alg = nullptr;
        BCRYPT_KEY_HANDLE key = nullptr;
        bool ok = false;

        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) >= 0) {
            uint8_t blob[sizeof(BCRYPT_ECCKEY_BLOB) + DeltaRing::kPublicKeySize + 32]{};
            auto* header = reinterpret_cast<BCRYPT_ECCKEY_BLOB*>(blob);
            header->dwMagic = BCRYPT_ECDSA_PRIVATE_P256_MAGIC;
            header->cbKey = 32;
            std::memcpy(blob + sizeof(BCRYPT_ECCKEY_BLOB),
                        DeltaRing::kTestPublicKey, DeltaRing::kPublicKeySize);
            std::memcpy(blob + sizeof(BCRYPT_ECCKEY_BLOB) + DeltaRing::kPublicKeySize,
                        kTestPrivateKey, sizeof(kTestPrivateKey));

            if (BCryptImportKeyPair(alg, nullptr, BCRYPT_ECCPRIVATE_BLOB, &key,
                                    blob, sizeof(blob), 0) >= 0) {
                ULONG sig_len = 0;
                if (BCryptSignHash(key, nullptr, digest, sizeof(digest),
                                   out_sig, DeltaRing::kSignatureSize, &sig_len, 0) >= 0 &&
                    sig_len == DeltaRing::kSignatureSize) {
                    ok = true;
                }
            }
        }

        if (key)
            BCryptDestroyKey(key);
        if (alg)
            BCryptCloseAlgorithmProvider(alg, 0);
        return ok;
    }

    inline std::string MakeSignedManifest(std::string_view version,
                                          uint64_t loader_size, const std::string& loader_hex,
                                          uint64_t mod_size, const std::string& mod_hex,
                                          bool trailing_lf = true) {
        std::string payload;
        payload += "deltaring 1\n";
        payload += "version ";
        payload += version;
        payload += "\n";
        payload += "file WTSAPI32.dll " + std::to_string(loader_size) + " " + loader_hex + "\n";
        payload += "file DeltaRing.dll " + std::to_string(mod_size) + " " + mod_hex;
        if (trailing_lf)
            payload += "\n";

        uint8_t sig[DeltaRing::kSignatureSize]{};
        if (!SignMessage(payload, sig))
            return {};
        return "signature " + Base64Encode(sig, sizeof(sig)) + "\n" + payload;
    }

    inline std::string MakeSignedManifestFromBytes(std::string_view version,
                                                   const std::vector<uint8_t>& loader_bytes,
                                                   const std::vector<uint8_t>& mod_bytes) {
        uint8_t lh[DeltaRing::kSha256Size]{};
        uint8_t mh[DeltaRing::kSha256Size]{};
        DeltaRing::Sha256Bytes(loader_bytes.data(), loader_bytes.size(), lh);
        DeltaRing::Sha256Bytes(mod_bytes.data(), mod_bytes.size(), mh);
        return MakeSignedManifest(version, loader_bytes.size(), DeltaRing::HexEncode(lh, sizeof(lh)),
                                  mod_bytes.size(), DeltaRing::HexEncode(mh, sizeof(mh)));
    }
}
