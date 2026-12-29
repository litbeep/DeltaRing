<p align="center">
  <img src="docs/images/banner.png" alt="DeltaRing: split-screen and co-op for Halo: The Master Chief Collection" width="100%">
</p>

<p align="center">
  <a href="https://github.com/litbeep/DeltaRing/releases/latest"><img src="https://img.shields.io/github/v/release/litbeep/DeltaRing?label=download" alt="Latest release"></a>
  <a href="https://github.com/litbeep/DeltaRing/actions/workflows/build.yml"><img src="https://github.com/litbeep/DeltaRing/actions/workflows/build.yml/badge.svg?branch=main" alt="Build status"></a>
</p>

DeltaRing is a free mod for the Steam version of Halo: The Master Chief Collection. It adds split-screen for up to four players to every game, and online Halo CE co-op for more than two. It's a fork of [AlphaRing](https://github.com/WinterSquire/AlphaRing).

| Halo CE: 4 players on one screen | Halo CE co-op: all 16 players' views in Cursed Halo Again |
|---|---|
| <img src="docs/images/halo-ce-4-players.jpg" alt="Four players in split-screen beside the crashed lifeboat in Halo CE" width="430"> | <img src="docs/images/halo-ce-16-players.jpg" alt="All 16 players' views at the start line of a Halo Kart race" width="430"> |

| Halo 2 | Halo: Reach | Halo 4 with a [mod](https://steamcommunity.com/sharedfiles/filedetails/?id=3153235187) |
|---|---|---|
| <img src="https://github.com/user-attachments/assets/0b5a5109-f602-424f-a9ec-51e35da832b8" alt="Two players in Halo 2, one view above the other" width="280"> | <img src="https://github.com/user-attachments/assets/6255730f-e1e7-495b-afb8-152e93d0d070" alt="Four players in Halo: Reach" width="280"> | <img src="https://github.com/WinterSquire/AlphaRing/assets/135317392/5359868c-c5db-4300-9805-84c61b0bd8ee" alt="Four players in Halo 4" width="280"> |

## Features

- **[Split-screen](docs/guide/split-screen.md)** for 2-4 players in every game, stacked or side by side
- **[Online co-op](docs/guide/online-co-op.md)** in Halo CE for up to 16 players (experimental)
- **[Cursed Halo Again](docs/guide/online-co-op.md#cursed-halo-again)** in co-op with more than two players, with extra karts for the races (experimental)
- **[Hot join](docs/guide/players-and-hot-join.md)**: pick up a controller and press A, even in the middle of a mission (experimental)
- **[Spawn menus](docs/guide/spawn-menus.md)** for vehicles, weapons and AI in the Halo CE, Halo 2, Halo 3 and ODST campaigns
- **[Per-player HUD](docs/guide/hud.md)**: size, position and colour
- **[Halo 3 tools](docs/guide/halo-3-tools.md)**: camera and object browser

## Install

1. Download **DeltaRingSetup.exe** from the [latest release](https://github.com/litbeep/DeltaRing/releases/latest).
2. Run it and click **Install**. Windows may warn about an unknown publisher, because Setup has no paid certificate.
3. Start the game with **anti-cheat (EAC) off**.

DeltaRing then updates itself when the game starts. To remove it, run Setup again and click **Uninstall**.

Installing by hand, or on Steam Deck or Linux? See [Installation](docs/guide/installation.md).

## Play

1. At MCC's menus, press `F4` to open the "Xbox 360" menu.
2. Add players and give each one a controller.
3. Close the menu and start a game.

| Menu | Keyboard | Controller |
|---|---|---|
| "Xbox 360" menu: players and controllers | `F4` | `Start` + left stick click |
| Advanced Menu: everything else | `F1` | `Start` + right stick click |
| Spawn menu, in a mission | | `D-pad Down` |

In the Advanced Menu, a controller moves the mouse with the right stick and clicks with `RB`. While either menu is open, the game gets no input.

To change these buttons, see [Configuration](docs/guide/configuration.md).

## More

- [Change notes](CHANGELOG.md): what's new in each release
- [Configuration](docs/guide/configuration.md): buttons, controller profiles and settings files
- [Building from source](docs/BUILDING.md) and developer documentation

## Credits

- [WinterSquire](https://github.com/WinterSquire/AlphaRing) for the original AlphaRing ([Discord](https://discord.gg/TUyAnCrpuz))
- [kirklandsig](https://github.com/kirklandsig/AlphaRing) for controller binding, Proton fixes, side by side in every game, Anniversary graphics with 3-4 players, the per-player HUD, the spawn menus, the Players window and hot join
- [XiaoDanny](https://github.com/XiaoDanny) for Halo Reach's vertical split, per-player FOV and render-quality controls
- [Priception](https://github.com/Priception) for UI controller support, and help with the interface and crashes
- [Assembly](https://github.com/XboxChaos/Assembly) for the tag group research and the scenario layouts the spawn menus use
- [Blender](https://github.com/blender/blender) for the bezier curve calculation

DeltaRing is a free fan project. It isn't affiliated with or endorsed by Microsoft. Halo, and the art and sounds from Halo in DeltaRing Setup, belong to Microsoft.
