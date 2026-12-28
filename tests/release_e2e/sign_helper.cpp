#include "common/Signature.h"
#include "../release_test_key.h"

#include <Windows.h>

#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#include <string>
#include <vector>

namespace {
    bool ReadAll(const char* path, std::vector<uint8_t>& out) {
        FILE* f = std::fopen(path, "rb");
        if (!f)
            return false;
        std::fseek(f, 0, SEEK_END);
        const long sz = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        if (sz < 0) {
            std::fclose(f);
            return false;
        }
        out.resize(static_cast<size_t>(sz));
        if (sz > 0 && std::fread(out.data(), 1, static_cast<size_t>(sz), f) != static_cast<size_t>(sz)) {
            std::fclose(f);
            return false;
        }
        std::fclose(f);
        return true;
    }
}

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: release_e2e_sign <version> <loader_path> <mod_path>\n");
        return 2;
    }
    std::vector<uint8_t> loader_bytes;
    std::vector<uint8_t> mod_bytes;
    if (!ReadAll(argv[2], loader_bytes)) {
        std::fprintf(stderr, "failed to read loader: %s\n", argv[2]);
        return 1;
    }
    if (!ReadAll(argv[3], mod_bytes)) {
        std::fprintf(stderr, "failed to read mod: %s\n", argv[3]);
        return 1;
    }

    const std::string manifest = DeltaRingTest::MakeSignedManifestFromBytes(
        argv[1], loader_bytes, mod_bytes);
    if (manifest.empty()) {
        std::fprintf(stderr, "failed to sign manifest\n");
        return 1;
    }
    // Manifest requires LF line endings; prevent CRT text-mode CRLF translation.
    _setmode(_fileno(stdout), _O_BINARY);
    std::fwrite(manifest.data(), 1, manifest.size(), stdout);
    return 0;
}
