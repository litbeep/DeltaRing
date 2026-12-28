# Installation

[← Back to the README](../../README.md)

DeltaRing needs the **Steam** version of Halo: The Master Chief Collection, started with **anti-cheat (EAC) off**. The Microsoft Store / Game Pass version isn't supported.

## With Setup (Windows)

1. Download **DeltaRingSetup.exe** from the [latest release](https://github.com/litbeep/DeltaRing/releases/latest).
2. Run it and click **Install**. It finds the game by itself.
3. Start the game with anti-cheat off.

- **Windows may warn about an unknown publisher**, because Setup has no paid certificate. Its SHA-256 is in the release notes.
- Setup can add a Windows Security exclusion for the mod's two files. It asks first and does nothing without your yes.

### Updates

DeltaRing looks for an update each time the game starts. Without a connection, the installed version runs. If Setup offers **Repair**, use it: it replaces files that are missing, damaged or from an older release.

### Uninstalling

Run Setup again and click **Uninstall**. Your settings and saves stay.

## By hand

1. Install the latest [Microsoft Visual C++ Redistributable](https://aka.ms/vs/17/release/vc_redist.x64.exe).
2. Copy `WTSAPI32.dll` and `DeltaRing.dll` from the release into `Halo The Master Chief Collection\MCC\Binaries\Win64`.
3. Start the game with anti-cheat off.

## Steam Deck and Linux

Proton support comes from AlphaRing, where it was tested on Batocera with its unofficial Steam add-on. DeltaRing's own loader and Setup haven't been tried under Proton yet, so install by hand.

1. Copy the two DLLs as described above.
2. In Steam, right-click the game → **Properties** → **Compatibility**, and force a Proton version (9.0, Experimental or GE).
3. Set these launch options:
   ```
   WINEDLLOVERRIDES="WTSAPI32=n,b" %command%
   ```
4. For 8BitDo and other non-Xbox controllers, turn on **Steam Input** (Steam → Settings → Controller). Without it some buttons, like A or the stick clicks, may not be detected.

## After an MCC update

DeltaRing is made for MCC 1.3528. On another build it searches each game for the places it needs:

- A feature whose place can't be found stays off, and the log says so (`[Offsets]`).
- If something it needs in MCC itself is missing, the whole mod stays off and the game runs unmodified.

This was tested with a simulated update, not yet with a real one.
