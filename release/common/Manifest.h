#pragma once

#include "common/PublicKey.h"
#include "common/Signature.h"
#include "common/Version.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace DeltaRing {
    inline constexpr size_t kMaxManifestBytes = 4096;
    inline constexpr uint64_t kMaxAssetBytes = 64ULL * 1024ULL * 1024ULL;

    struct ManifestFile {
        std::string name;
        uint64_t size = 0;
        uint8_t sha256[kSha256Size]{};
    };

    struct Manifest {
        Version version{};
        ManifestFile loader;
        ManifestFile mod;
        std::string raw;
    };

    enum class ManifestError {
        Ok = 0,
        TooLarge,
        BadFormat,
        BadSignature,
        BadVersion,
        BadFile,
        MissingField,
        DuplicateField,
    };

    const char* ManifestErrorString(ManifestError err) noexcept;

    // Verifies the ECDSA P-256 signature on line 1 over all bytes after the first LF
    // before parsing any payload lines.
    ManifestError ParseAndVerifyManifest(std::string_view text, Manifest& out,
                                         const uint8_t public_key[kPublicKeySize] = kPublicKey) noexcept;

    const ManifestFile* FindFile(const Manifest& m, std::string_view name) noexcept;
}
