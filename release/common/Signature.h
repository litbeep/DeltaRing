#pragma once

#include "common/PublicKey.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace DeltaRing {
    inline constexpr size_t kSha256Size = 32;
    inline constexpr size_t kSignatureSize = 64;

    bool Sha256Bytes(const void* data, size_t size, uint8_t out[kSha256Size]) noexcept;
    bool Sha256File(const std::wstring& path, uint8_t out[kSha256Size], uint64_t* out_size = nullptr) noexcept;

    std::string HexEncode(const uint8_t* data, size_t size) noexcept;
    bool HexDecodeLower(std::string_view hex, uint8_t* out, size_t expected_bytes) noexcept;
    bool Base64DecodeStrict(std::string_view text, std::vector<uint8_t>& out) noexcept;

    // Verifies a raw 64-byte ECDSA P-256 signature (r || s) over message's SHA-256 digest.
    // Always returns false for an all-zero public key.
    bool VerifySignature(const uint8_t* message, size_t message_size,
                         const uint8_t signature[kSignatureSize],
                         const uint8_t public_key[kPublicKeySize]) noexcept;

    bool VerifySignature(const uint8_t* message, size_t message_size,
                         const uint8_t signature[kSignatureSize]) noexcept;
}
