# Configuration

[← Back to the README](../../README.md)

Most settings are in the menus and are saved by themselves. Only the menu buttons need a text file.

## Menu buttons

Edit `alpha_ring_menu.cfg` in `Halo The Master Chief Collection\MCC\Binaries\Win64`. The mod creates it at its first start and reads it when MCC starts.

| Setting | Default | Opens |
|---|---|---|
| `open_menu_keyboard` | `F4` | "Xbox 360" menu |
| `open_menu_controller` | `START+LEFT_THUMB` | "Xbox 360" menu |
| `open_debug_keyboard` | `F1` | Advanced Menu |
| `open_debug_controller` | `START+RIGHT_THUMB` | Advanced Menu |
| `spawn_menu_controller` | `DPAD_DOWN` | a player's [spawn menu](spawn-menus.md); `NONE` turns it off |

`spawn_menu_controller` isn't in the file at first; add the line yourself. For example:

```ini
open_menu_keyboard=F6
spawn_menu_controller=BACK+DPAD_DOWN
```

- **Buttons:** `A`, `B`, `X`, `Y`, `START`, `BACK`, `LEFT_SHOULDER`, `RIGHT_SHOULDER`, `LEFT_THUMB`, `RIGHT_THUMB`, `DPAD_UP`, `DPAD_DOWN`, `DPAD_LEFT`, `DPAD_RIGHT`. Join several with `+`.
- **Keys:** `F1` to `F12`, `A` to `Z`, `ENTER`, `ESCAPE`, `SPACE`, `TAB`.
- The two menus must not share a controller combo. A setting with a typo keeps its default.

## Controller profiles

There are six to start with: Default, Southpaw, Boxer, Green Thumb, Bumper Jumper and Recon. Change them in the Advanced Menu → **Splitscreen**, where *Bind* takes the next button you press.

`alpha_ring_menu.cfg` lists the same profiles (`d_jump = A` and so on), but those lines only count the first time the menus run.

## Dev Tools

Advanced Menu → **Dev Tools** holds the display options:

- [Split-screen layout and Anniversary graphics with 3-4 players](split-screen.md)
- [Black bars and Reach's field of view](split-screen.md#black-bars-and-field-of-view)
- [Halo 2's HUD on wide screens](hud.md#wide-screens)

Leave the entries named `splitscreen_patch` on: split-screen needs them.

## Files

All are in the `Win64` folder. Delete a settings file while the game is closed to go back to the defaults.

| File | Contents |
|---|---|
| `alpha_ring_menu.cfg` | menu buttons |
| `alpha_ring_menu.bin` | players, controller profiles, saved characters |
| `alpha_ring_splitscreen.cfg` | layout, Anniversary option, Reach's field of view |
| `alpha_ring_patches.cfg` | Dev Tools checkboxes |
| `alpha_ring_coop_halo1_*.sav` | [online co-op](online-co-op.md) checkpoints |
| `alpha_ring_info.log` | the mod's log, useful for bug reports |
| `deltaring_update.log` | what the updater did at the last start |

**Not saved:** the [HUD settings](hud.md), hot join, and each player's species.
