#include <Windows.h>

#ifndef FAKE_MOD_VERSION
#define FAKE_MOD_VERSION "0.0.0"
#endif

extern "C" __declspec(dllexport) const char* __cdecl FakeVersion() {
    return FAKE_MOD_VERSION;
}

BOOL APIENTRY DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(hinst);
    return TRUE;
}
