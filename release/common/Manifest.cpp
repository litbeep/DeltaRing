#include "common/Manifest.h"

#include <limits>
#include <vector>

namespace DeltaRing {
    namespace {
        bool ParseUint64Strict(std::string_view text, uint64_t& out) noexcept {
            if (text.empty() || text.size() > 20)
                return false;
            if (text.size() > 1 && text[0] == '0')
                return false;
            uint64_t value = 0;
            for (char c : text) {
                if (c < '0' || c > '9')
                    return false;
                const uint64_t digit = static_cast<uint64_t>(c - '0');
                if (value > (std::numeric_limits<uint64_t>::max() - digit) / 10)
                    return false;
                value = value * 10 + digit;
            }
            out = value;
            return true;
        }

        std::vector<std::string_view> SplitLinesLF(std::string_view text) {
            std::vector<std::string_view> lines;
            size_t pos = 0;
            while (pos < text.size()) {
                const size_t nl = text.find('\n', pos);
                if (nl == std::string_view::npos) {
                    lines.push_back(text.substr(pos));
                    break;
                }
                lines.push_back(text.substr(pos, nl - pos));
                pos = nl + 1;
            }
            return lines;
        }
    }

    const char* ManifestErrorString(ManifestError err) noexcept {
        switch (err) {
        case ManifestError::Ok:             return "ok";
        case ManifestError::TooLarge:       return "manifest too large";
        case ManifestError::BadFormat:      return "bad manifest format";
        case ManifestError::BadSignature:   return "bad manifest signature";
        case ManifestError::BadVersion:     return "bad version";
        case ManifestError::BadFile:        return "bad file entry";
        case ManifestError::MissingField:   return "missing manifest field";
        case ManifestError::DuplicateField: return "duplicate manifest field";
        }
        return "unknown manifest error";
    }

    ManifestError ParseAndVerifyManifest(std::string_view text, Manifest& out,
                                         const uint8_t public_key[kPublicKeySize]) noexcept {
        out = {};
        if (text.empty())
            return ManifestError::BadFormat;
        if (text.size() > kMaxManifestBytes)
            return ManifestError::TooLarge;
        if (text.find('\r') != std::string_view::npos || text.find('\0') != std::string_view::npos)
            return ManifestError::BadFormat;

        try {
            const size_t first_nl = text.find('\n');
            if (first_nl == std::string_view::npos || first_nl + 1 >= text.size())
                return ManifestError::BadFormat;

            const std::string_view sig_line = text.substr(0, first_nl);
            constexpr std::string_view kSigPrefix = "signature ";
            if (sig_line.substr(0, kSigPrefix.size()) != kSigPrefix)
                return ManifestError::BadFormat;

            std::vector<uint8_t> sig_bytes;
            if (!Base64DecodeStrict(sig_line.substr(kSigPrefix.size()), sig_bytes) ||
                sig_bytes.size() != kSignatureSize) {
                return ManifestError::BadSignature;
            }

            const std::string_view payload = text.substr(first_nl + 1);
            if (!VerifySignature(reinterpret_cast<const uint8_t*>(payload.data()), payload.size(),
                                 sig_bytes.data(), public_key)) {
                return ManifestError::BadSignature;
            }

            const auto lines = SplitLinesLF(payload);
            if (lines.empty() || lines[0] != "deltaring 1")
                return ManifestError::BadFormat;

            bool has_version = false;
            bool has_loader = false;
            bool has_mod = false;

            for (size_t i = 1; i < lines.size(); ++i) {
                const std::string_view line = lines[i];
                if (line.empty())
                    return ManifestError::BadFormat;

                if (line.substr(0, 8) == "version ") {
                    if (has_version)
                        return ManifestError::DuplicateField;
                    auto v = ParseVersion(line.substr(8));
                    if (!v)
                        return ManifestError::BadVersion;
                    out.version = *v;
                    has_version = true;
                    continue;
                }

                if (line.substr(0, 5) == "file ") {
                    const std::string_view rest = line.substr(5);
                    const size_t sp1 = rest.find(' ');
                    if (sp1 == std::string_view::npos)
                        return ManifestError::BadFile;
                    const size_t sp2 = rest.find(' ', sp1 + 1);
                    if (sp2 == std::string_view::npos || rest.find(' ', sp2 + 1) != std::string_view::npos)
                        return ManifestError::BadFile;

                    const std::string_view name = rest.substr(0, sp1);
                    const std::string_view size_str = rest.substr(sp1 + 1, sp2 - sp1 - 1);
                    const std::string_view hash_str = rest.substr(sp2 + 1);

                    ManifestFile* target = nullptr;
                    if (name == "WTSAPI32.dll") {
                        if (has_loader)
                            return ManifestError::DuplicateField;
                        target = &out.loader;
                        has_loader = true;
                    } else if (name == "DeltaRing.dll") {
                        if (has_mod)
                            return ManifestError::DuplicateField;
                        target = &out.mod;
                        has_mod = true;
                    } else {
                        return ManifestError::BadFile;
                    }

                    uint64_t file_size = 0;
                    if (!ParseUint64Strict(size_str, file_size) || file_size == 0 || file_size > kMaxAssetBytes)
                        return ManifestError::BadFile;

                    if (!HexDecodeLower(hash_str, target->sha256, kSha256Size))
                        return ManifestError::BadFile;

                    target->name = std::string(name);
                    target->size = file_size;
                    continue;
                }

                return ManifestError::BadFormat;
            }

            if (!has_version || !has_loader || !has_mod)
                return ManifestError::MissingField;

            out.raw = std::string(text);
            return ManifestError::Ok;
        } catch (...) {
            out = {};
            return ManifestError::BadFormat;
        }
    }

    const ManifestFile* FindFile(const Manifest& m, std::string_view name) noexcept {
        if (name == m.loader.name)
            return &m.loader;
        if (name == m.mod.name)
            return &m.mod;
        return nullptr;
    }
}
