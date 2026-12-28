#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace DeltaRing {
    struct Version {
        uint32_t major = 0;
        uint32_t minor = 0;
        uint32_t patch = 0;

        bool operator==(const Version& other) const {
            return major == other.major && minor == other.minor && patch == other.patch;
        }
        bool operator!=(const Version& other) const { return !(*this == other); }
        bool operator<(const Version& other) const {
            if (major != other.major)
                return major < other.major;
            if (minor != other.minor)
                return minor < other.minor;
            return patch < other.patch;
        }
        bool operator<=(const Version& other) const { return !(other < *this); }
        bool operator>(const Version& other) const { return other < *this; }
        bool operator>=(const Version& other) const { return !(*this < other); }
    };

    inline constexpr wchar_t kProductName[] = L"DeltaRing";
    inline constexpr wchar_t kModDescription[] = L"DeltaRing";
    inline constexpr wchar_t kLoaderDescription[] = L"DeltaRing loader";

    // Strict x.y.z parser: digits only, no leading zeros (except "0"), each part <= 65535.
    std::optional<Version> ParseVersion(std::string_view text) noexcept;
    std::string FormatVersion(const Version& v) noexcept;

    struct FileIdentity {
        bool has_version = false;
        Version version{};
        std::wstring product_name;
        std::wstring file_description;
        std::wstring original_filename;
    };

    // Reads VERSIONINFO without loading the file as code.
    bool ReadFileIdentity(const std::wstring& path, FileIdentity& out) noexcept;
    std::optional<Version> ReadFileVersion(const std::wstring& path) noexcept;

    bool IsOurFile(const FileIdentity& id, std::wstring_view expected_description = L"") noexcept;
    bool IsOurMod(const std::wstring& path) noexcept;
    bool IsOurLoader(const std::wstring& path) noexcept;
}
