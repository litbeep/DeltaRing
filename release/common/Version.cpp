#include "common/Version.h"

#include <Windows.h>

#include <cstdio>
#include <vector>

namespace DeltaRing {
    namespace {
        bool ParsePart(std::string_view part, uint32_t& out) noexcept {
            if (part.empty() || part.size() > 5)
                return false;
            if (part.size() > 1 && part[0] == '0')
                return false;
            uint32_t value = 0;
            for (char c : part) {
                if (c < '0' || c > '9')
                    return false;
                value = value * 10u + static_cast<uint32_t>(c - '0');
            }
            if (value > 65535u)
                return false;
            out = value;
            return true;
        }

        std::wstring QueryStringValue(const void* data, DWORD lang, DWORD code_page,
                                      const wchar_t* name) noexcept {
            wchar_t key[128]{};
            std::swprintf(key, 128, L"\\StringFileInfo\\%04x%04x\\%s", lang, code_page, name);
            wchar_t* value = nullptr;
            UINT len = 0;
            if (!VerQueryValueW(data, key, reinterpret_cast<void**>(&value), &len) || !value || len == 0)
                return {};
            // len includes the terminating NUL when present.
            size_t count = len;
            while (count > 0 && value[count - 1] == L'\0')
                --count;
            return std::wstring(value, count);
        }
    }

    std::optional<Version> ParseVersion(std::string_view text) noexcept {
        const size_t dot1 = text.find('.');
        if (dot1 == std::string_view::npos)
            return std::nullopt;
        const size_t dot2 = text.find('.', dot1 + 1);
        if (dot2 == std::string_view::npos)
            return std::nullopt;
        if (text.find('.', dot2 + 1) != std::string_view::npos)
            return std::nullopt;

        Version v{};
        if (!ParsePart(text.substr(0, dot1), v.major))
            return std::nullopt;
        if (!ParsePart(text.substr(dot1 + 1, dot2 - dot1 - 1), v.minor))
            return std::nullopt;
        if (!ParsePart(text.substr(dot2 + 1), v.patch))
            return std::nullopt;
        return v;
    }

    std::string FormatVersion(const Version& v) noexcept {
        try {
            char buf[64]{};
            std::snprintf(buf, sizeof(buf), "%u.%u.%u", v.major, v.minor, v.patch);
            return std::string(buf);
        } catch (...) {
            return {};
        }
    }

    bool ReadFileIdentity(const std::wstring& path, FileIdentity& out) noexcept {
        out = {};
        if (path.empty())
            return false;

        try {
            DWORD unused = 0;
            const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &unused);
            if (size == 0)
                return false;

            std::vector<uint8_t> buf(size);
            if (!GetFileVersionInfoW(path.c_str(), 0, size, buf.data()))
                return false;

            VS_FIXEDFILEINFO* fixed = nullptr;
            UINT fixed_len = 0;
            if (VerQueryValueW(buf.data(), L"\\", reinterpret_cast<void**>(&fixed), &fixed_len) &&
                fixed && fixed_len >= sizeof(VS_FIXEDFILEINFO) &&
                fixed->dwSignature == 0xFEEF04BDu) {
                out.has_version = true;
                out.version.major = HIWORD(fixed->dwFileVersionMS);
                out.version.minor = LOWORD(fixed->dwFileVersionMS);
                out.version.patch = HIWORD(fixed->dwFileVersionLS);
            }

            struct LangAndCodePage {
                WORD language;
                WORD code_page;
            };

            LangAndCodePage* translations = nullptr;
            UINT trans_bytes = 0;
            if (VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation",
                               reinterpret_cast<void**>(&translations), &trans_bytes) &&
                translations && trans_bytes >= sizeof(LangAndCodePage)) {
                const size_t count = trans_bytes / sizeof(LangAndCodePage);
                for (size_t i = 0; i < count; ++i) {
                    auto product = QueryStringValue(buf.data(), translations[i].language,
                                                    translations[i].code_page, L"ProductName");
                    auto desc = QueryStringValue(buf.data(), translations[i].language,
                                                 translations[i].code_page, L"FileDescription");
                    auto orig = QueryStringValue(buf.data(), translations[i].language,
                                                 translations[i].code_page, L"OriginalFilename");
                    if (!product.empty() || !desc.empty() || !orig.empty()) {
                        out.product_name = std::move(product);
                        out.file_description = std::move(desc);
                        out.original_filename = std::move(orig);
                        break;
                    }
                }
            }

            if (out.product_name.empty() && out.file_description.empty()) {
                static constexpr LangAndCodePage kFallbacks[] = {
                    {0x0409, 0x04B0},
                    {0x0409, 0x04E4},
                    {0x0000, 0x04B0},
                };
                for (const auto& fb : kFallbacks) {
                    auto product = QueryStringValue(buf.data(), fb.language, fb.code_page, L"ProductName");
                    auto desc = QueryStringValue(buf.data(), fb.language, fb.code_page, L"FileDescription");
                    auto orig = QueryStringValue(buf.data(), fb.language, fb.code_page, L"OriginalFilename");
                    if (!product.empty() || !desc.empty() || !orig.empty()) {
                        out.product_name = std::move(product);
                        out.file_description = std::move(desc);
                        out.original_filename = std::move(orig);
                        break;
                    }
                }
            }

            return out.has_version || !out.product_name.empty();
        } catch (...) {
            out = {};
            return false;
        }
    }

    std::optional<Version> ReadFileVersion(const std::wstring& path) noexcept {
        FileIdentity id{};
        if (!ReadFileIdentity(path, id) || !id.has_version)
            return std::nullopt;
        return id.version;
    }

    bool IsOurFile(const FileIdentity& id, std::wstring_view expected_description) noexcept {
        if (id.product_name != kProductName)
            return false;
        if (!expected_description.empty() && id.file_description != expected_description)
            return false;
        return true;
    }

    bool IsOurMod(const std::wstring& path) noexcept {
        FileIdentity id{};
        return ReadFileIdentity(path, id) && IsOurFile(id, kModDescription);
    }

    bool IsOurLoader(const std::wstring& path) noexcept {
        FileIdentity id{};
        return ReadFileIdentity(path, id) && IsOurFile(id, kLoaderDescription);
    }
}
