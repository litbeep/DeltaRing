# Releasing DeltaRing

How players get the mod, how it stays up to date, and what to do for a release.

## What is installed

In `Halo The Master Chief Collection\MCC\Binaries\Win64`:

| File | What it is |
|---|---|
| `WTSAPI32.dll` | the loader (`release/loader`). MCC loads a DLL of this name by itself. It checks for an update, then loads the mod |
| `DeltaRing.dll` | the mod: the CMake target `WTSAPI32` under another name. The bench still uses `build\WTSAPI32.dll` directly, without the loader |
| `deltaring.txt` | the signed list of the installed release |
| `deltaring_update.log` | what the loader did at the last start |
| `WTSAPI32.dll.before-deltaring` | another mod's file that was there before (AlphaRing, or a DeltaRing copied by hand). Setup puts it back when it uninstalls |

## The update at the start of the game

1. Windows loads the loader with the game. In `DllMain` it only redirects the game's entry point to itself: network and windows aren't allowed there.
2. Before the game's first instruction it restores the entry point and asks GitHub for `releases/latest/download/deltaring.txt` (5 s at most, and after 8 s the game starts whatever the check hangs in).
3. The list counts only with a valid signature (ECDSA P-256, public key in `release/common/PublicKey.h`). It holds the version, and size and SHA-256 of both DLLs. Older versions than the installed one are refused.
4. If it is newer, or `DeltaRing.dll` is missing or damaged, a small window shows the download. "Skip" starts the game with the installed version. The new file is checked, then swapped in; an interrupted swap is put right at the next start.
5. The mod is loaded and the game starts. Whatever goes wrong before, the game starts.

**The loader never replaces itself.** A broken one would keep MCC from starting. Only Setup does it; if a release changes the loader, say in the notes that everybody should run Setup once ("Repair" or "Update"). After an automatic update the installed loader is therefore from an earlier release. Setup says so and offers Repair; only a file that is really missing or damaged is called that.
A local build with a higher version than the latest release is left alone, one with the same version is replaced: raise `VERSION` before trying a build by hand in an installed game.

## Setup

`DeltaRingSetup.exe` (`release/installer`) finds the Steam installation, shows the installed and the latest version and has one button: Install, Update to x.y.z, Repair, Uninstall, or Try again without a connection. It downloads the latest release, so an old Setup still installs the newest version.
It is the 2003 installer of Halo for Windows in looks: its screens, buttons, sounds and icon are in `release/installer/art`, taken from the disc by `uv run tools/release/import_setup_art.py HALO.iso`. **They belong to Microsoft**; the only change is that the logos of the three companies are painted over. Places, colours and fonts are in `Theme.h` (from the original's `LAYOUTFILE`), painting in `Window.cpp`, pictures and sounds in `Art.cpp`.
Before a first install it offers a Windows Security exclusion for the two DLLs, never without asking; Windows asks for administrator rights then. The download itself is still scanned. The Microsoft Store edition isn't supported: its folder can't be written.
Setup isn't signed with a Windows certificate, so SmartScreen warns about an unknown publisher.

## One-time preparation

Done on 2026-12-27; kept here in case it has to be repeated.

1. On GitHub, Settings > Environments > New environment `release`: required reviewer (yourself), deployment tags limited to `v*`.
2. `pwsh tools/release/new_key.ps1 -Backup D:\somewhere\deltaring_signing_key.txt`: makes the key, puts the private half into that environment and the backup, and the public half into `PublicKey.h`.
3. Commit `PublicKey.h`. With all zeros there the loader and Setup refuse every release.

A lost key can be restored from the backup. A new key (lost for good, or stolen) locks out every installed copy: everybody has to download and run the new Setup once.

## A release

1. Set `VERSION` and write that version's change notes in `CHANGELOG.md` (below), commit, and run `scratch\build.cmd` and `scratch\release_targets.cmd` (loader and Setup against a stand-in for the game).
2. Push, then tag: `git tag v0.1.0`, `git push origin v0.1.0`. The tag has to match `VERSION`.
3. `release.yml` builds and tests, waits for your approval, signs, and makes a **draft** release.
4. Read the draft, which starts with the change notes, then publish it as the latest release (`gh release edit v0.1.0 --draft=false --latest`). From that moment every copy updates at its next start. A pre-release isn't "latest" and reaches nobody by itself.

**Change notes:** every release has a section `## x.y.z` at the top of `CHANGELOG.md`; `release.yml` stops without one and puts it into the release (`tools/release/notes.ps1` prints it). Write for players: what they notice, in short plain sentences under "New" and "Fixed", no file names, addresses or internals. Say first if everybody in a co-op group needs the version, or should run Setup once. Leave out what players don't see. Add a line when such a change is committed, not only at the release.

A bad release can't be taken back by publishing an older one: release the old state under a higher version.
