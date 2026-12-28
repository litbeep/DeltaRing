#include "common/Version.h"

#include <Windows.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#define CHECK(expr)                                                                 \
    do {                                                                            \
        if (!(expr)) {                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);    \
            std::exit(1);                                                           \
        }                                                                           \
    } while (0)

int main() {
    using namespace DeltaRing;

    // Valid versions.
    auto v0 = ParseVersion("0.0.0");
    auto v1 = ParseVersion("0.1.0");
    auto v2 = ParseVersion("0.1.1");
    auto v3 = ParseVersion("0.2.0");
    auto v4 = ParseVersion("1.0.0");
    auto vmax = ParseVersion("65535.65535.65535");
    CHECK(v0 && v1 && v2 && v3 && v4 && vmax);
    CHECK(FormatVersion(*v1) == "0.1.0");
    CHECK(FormatVersion(*vmax) == "65535.65535.65535");

    // Ordering.
    CHECK(*v0 < *v1);
    CHECK(*v1 < *v2);
    CHECK(*v2 < *v3);
    CHECK(*v3 < *v4);
    CHECK((*v1 == Version{0, 1, 0}));
    CHECK(*v1 != *v2);
    CHECK(*v2 >= *v1);
    CHECK(*v1 <= *v1);
    CHECK(*v4 > *v3);

    // Invalid versions.
    CHECK(!ParseVersion(""));
    CHECK(!ParseVersion("0.1"));
    CHECK(!ParseVersion("0.1.0.0"));
    CHECK(!ParseVersion("v0.1.0"));
    CHECK(!ParseVersion("0.1.0 "));
    CHECK(!ParseVersion(" 0.1.0"));
    CHECK(!ParseVersion("01.0.0"));
    CHECK(!ParseVersion("0.01.0"));
    CHECK(!ParseVersion("0.1.00"));
    CHECK(!ParseVersion("0.-1.0"));
    CHECK(!ParseVersion("65536.0.0"));
    CHECK(!ParseVersion("1.a.0"));
    CHECK(!ParseVersion("1..0"));

    // ReadFileIdentity on a real system DLL (never loaded as code).
    wchar_t sys_dir[MAX_PATH]{};
    const UINT n = GetSystemDirectoryW(sys_dir, MAX_PATH);
    CHECK(n > 0 && n < MAX_PATH);
    const std::wstring kernel32 = std::wstring(sys_dir, n) + L"\\kernel32.dll";
    FileIdentity id{};
    CHECK(ReadFileIdentity(kernel32, id));
    CHECK(id.has_version);
    CHECK(id.version.major >= 6);
    CHECK(!IsOurFile(id));
    CHECK(!IsOurMod(kernel32));
    CHECK(!IsOurLoader(kernel32));

    // Missing file returns false cleanly.
    CHECK(!ReadFileVersion(L"Z:\\definitely_missing_deltaring_file.dll"));

    std::puts("release_version_test: PASS");
    return 0;
}
