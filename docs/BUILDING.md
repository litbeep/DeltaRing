# Building from source

[← Back to the README](../README.md)

You need:

- Visual Studio 2022 or its Build Tools, with the C++ desktop workload
- CMake 3.27 or newer
- [vcpkg](https://learn.microsoft.com/vcpkg/get_started/get-started), with `VCPKG_ROOT` set to its folder. It fetches SDL2 and SDL2_mixer.

In PowerShell, from the repo's folder:

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 `
  -DCMAKE_TOOLCHAIN_FILE="$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" `
  -DVCPKG_TARGET_TRIPLET=x64-windows-static-md
cmake --build build --config Release --target WTSAPI32
```

The result is `build/Release/WTSAPI32.dll`. To try it without the loader, copy it into the game's `MCC\Binaries\Win64` folder. If DeltaRing is installed there, copy it as `DeltaRing.dll` instead, and raise the number in `VERSION` before you build: the updater replaces a build that has the same version as the release.

The targets `loader`, `installer` and `tests` build the rest. The [build workflow](../.github/workflows/build.yml) shows the full set.

## More for developers

- [Releasing](RELEASE.md): the loader, Setup, signing and a release step by step
- [Online co-op](ONLINE_COOP.md): how it works inside
- [Reverse engineering](REVERSE_ENGINEERING.md): the notebook for all games
- [Test bench](TEST_BENCH.md): several hidden copies of MCC on one PC
