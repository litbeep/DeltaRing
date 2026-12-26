# Sync audit: Halo CE online co-op with Cursed Halo Again (2026-12-25)

MCC 1.3528.0.0, mod commit `81d0ea7` (DLL SHA-256 `dee4a4ab…`), Workshop mod 2962107814. What the game keeps as state, compared with what the mod keeps equal.
**bench** = seen on hidden copies on one PC, **code** = read in the binary, the mod's source or the map scripts, not run.

**Meant to be shared:** one world. Every machine simulates all of it and gets only the players' inputs from the host (lockstep), so nothing else is sent. A gap is therefore anything one machine decides from
something the others don't have: its own settings, files, buttons, loading time. Personal on purpose: camera, HUD layout, graphics mode, sound, first-person weapon, look settings.

**How equal it is when nothing goes wrong (bench):** the complete game state (5 MB, what a checkpoint holds: objects, AI, script threads and globals, devices, encounters) was compared, not just the random seed and player positions as before.
Missions 1, 2 and 3 with three machines: equal except for drawing, sound and per-view data, and one open point under "Not covered". The mod's own drift check only sees the random seed.

## Gaps, most important first

1. **FIXED after the audit (2026-12-25), see *Fix* below: loading a checkpoint broke the session when one PC had two players (checkpoint header `+292`)** - bench, 3 of 3 reloads with 3 machines and 4 players. Everything that loads a save is affected: everybody dead, "last checkpoint", skipping a cutscene.
   - *What happens:* some machines go back to the checkpoint, the others restart the mission. Seen: one client on a black screen for good while the others played on after a 10 s standstill (twice); one client 95 ticks behind in a different world (once).
     With wrong headers on all three machines, a skipped cutscene just starts the mission again.
   - *Cause:* a save is valid only if the player count in its header equals the live one (`0xACDDC4`). The header is written while the map loads (`0xACD668`). The mod first guesses one player per machine (`coop_setup`) and raises the count when the
     machines have agreed (`coop_create_players`), about 0.1 s too late on the bench. A copy with the log line `[CR] force-count at campaign-create: 3 -> 4` has the wrong header. In 6 of 6 starts with 4 players on 3 machines at least one copy had it; over the internet the agreement takes longer still.
   - *Proof:* with only that number corrected and a new save, 3 of 3 reloads were fine and equal. With 3 machines and one player each the header is right and the reload worked (1 of 1).
   - *Fix:* `ApplySaveHeader` in `online.cpp` writes the agreed count into the header (`*(0x2B259D8)+292`) right after the count is raised, before the players are created and before any save.
     3 machines with 4 players, two of them late: 3 of 3 reloads go back to the save, worlds equal. 2 machines with 3 players had the gap too (old DLL: both restart the mission); fixed, 2 of 2.
     A skipped cutscene starts over with the old DLL and goes on with the new one. Plain two-player co-op doesn't use the new code.
2. **FIXED after the audit (2026-12-25), see *Fix* below: the spawn menu worked in online missions (`src/mcc/spawn`)** - bench. A client pressed D-pad down and then A: a Pelican appeared on that machine only, `DESYNC tick=3344`, and the worlds moved further apart from there. D-pad down is the default button and A is jump, so it can happen by accident.
   Hot join and Anniversary for 3-4 players were switched off online, spawning was not. The same went for "Execute HaloScript" in the overlay's Engine window (code).
   - *Fix:* both are refused while `Splitscreen::OnlineMission` is true; the spawn command checks again on the game thread. The player menu keeps its MY HUD page, which only changes drawing.
     Three machines: D-pad down, A, RB, A on every one of them, and the spawn command sent past the menu, spawn nothing, whole game state equal, also in the next mission; the host alone in the same process afterwards can spawn again.
     The old DLL with two machines: a Pelican and a weapon on one machine only, seeds and 895 words of state differ. The two overlay windows need a mouse, which the bench doesn't have: checked by reading only.
   - *Left:* Halo 2, Halo 3 and ODST have the same menu, and the mod doesn't know there whether a mission is online (code).
3. **Nothing happens after a drift** - bench. The first difference is written to the log and that is all: nobody is told, and the game goes on in two worlds. Loading a checkpoint from before the drift should repair it; a checkpoint saved after it keeps it (code).
   Also, a client that receives ticks but no longer plays them (gap 1) stays frozen: the host gives up on it after 10 s, but the client never leaves or tries again.
4. **A mission can't be resumed with 3 or more machines** - bench. "Resume" says "Too many players", like Quickstart, so leaving halfway through means starting that mission again. The missions are long. Two machines: not tested.
5. **Host crash while the next mission loads** - bench, cause unknown. 3 of 6 changes of mission, always on the host: 2 of 4 with three machines, 1 of 2 in plain two-player co-op, so it isn't about the number of machines. Twice in the NVIDIA driver (`nvwgf2umx.dll`), once at `MCC+0x47C13B`, within seconds of the change.
   All six changes were made with `(game_won)` from the bench. Not tested: without the mod's DLL, or at a real end of a mission. In the first of these runs both clients also logged a `DESYNC` at the change; it did not come back.
6. **Two scripts wait for a second living player** - code. The end of The Silent Cartographer needs a player in both front seats of the Pelican, and `main_wave` in Cursed Halo's last level (zuh) starts the next wave only while `player1` is alive. The mod lets the others play on after a dropout, and the player count stays,
   so whoever is left alone can't finish either one.
7. **Only the first client's skip button counts** - code. The press travels in the engine's own input message (`0x56420`), which the mod sends from client 1 only. Machines 3 and 4, and second players, can't skip a cutscene; the host and client 1 can.
8. **The reverse pistol turns everybody's view over** - bench for the script function, code for the weapon. While `player0` or `player1` holds it, `reverse_pistol_update` calls `player0_look_invert_pitch`, on every machine: all three copies had their look setting inverted, not just the holder's. Nothing happens when players 3 or 4 hold it.
   The function also saves the setting to the player's profile (code). If the mission ends or the game closes while someone holds the weapon, the setting stays (seen after a change of mission), and the next map takes it for the normal one. The worlds stay equal.
9. **Scripts that know two players** - code, partly known before. The generator overload in Two Betrayals (3 times) hurts only `player0` and `player1`. In the races, lightning shrinks only their kart and them, but takes the controls from all four for 5 s; the lower health (70) is set for two.

## Decide

- **Crowd Control / Twitch effects:** ten maps read a number that an outside program writes into the game's memory. On one machine only, any effect splits the worlds. Options: leave it and warn (free), hold the number at 0 online (small), or send the host's number with the ticks so that all get the effect (medium, and it would be fun).
- **Special moves (kicks, barrage, jump)** switch themselves off in co-op, because the scripts read the buttons of the local player only. Leaving it is free; making them work means sending the button tests with the ticks and changing scripts that know only `player0`.
- **Restart and "last checkpoint" from a client** do nothing (bench). Fine if only the host should decide; otherwise it needs a request to the host.

## Fine as local

Reread this list in the next audit.

- **Classic / Anniversary graphics:** one copy got the Back button in the middle of a mission, the worlds stayed equal (bench; not checked that the picture changed).
- **`sound_impulse_time` (531 uses):** end time = tick + length stored in the map. Neither sound settings nor the language matter (code).
- **`game_saving`, `game_safe_to_save`, `camera_time`, `structure_bsp_index`:** counted in ticks, from simulation state (code).
- **`player_action_test_*`:** reads the local player, but only the tutorial and the special moves use it, and both are off in co-op (code).
- **Processors of different makes:** the engine turns FMA3 off in the math library (`0xB6A0D8`), and the simulation uses no approximate SSE instructions; only the Anniversary renderer does (code).
- **Launch options** (difficulty, skulls, machine list) are the same on every machine except for its own id (bench, with no skulls on).
- **Record ids of script globals and objects** count how often maps were loaded and differ between machines. Their values don't.

## Bugs of the original game

- **After every second mission everybody is back in the menu.** Mission 1 to 2, or 2 to 3, goes on by itself; the change after that ends the session. Same in plain two-player co-op (bench). The clients then stand in a frozen picture for 20 s, because the host doesn't announce this kind of exit; that part is ours to improve.
- `kill_box_1` in Two Betrayals hurts `player0` twice and `player1` never (code).

## Not covered

- Missions 4 to 17 only by reading scripts in this audit (their openings were compared by seed and position before). Whole missions, and bosses, vehicles and fights with the full comparison.
- In mission 2 with a split-screen host, 53 to 59 words of a block that wasn't identified (allocated at `0xCABF40`) differ between the host and both clients. The seeds stayed equal. Probably per-view data, not checked.
- Four machines (three were used, with up to four players), delay and loss during reloads, the real internet, different PCs.
- Joining late or rejoining after leaving, which isn't supported. A client dropping out while a checkpoint loads.
- Skulls and other difficulties. The real skip button: the bench's controller didn't trigger it, so the host's skip marker was set by hand.
- One word of the "start" block (offset 22456, global `0x2EA8740`) differs between host and client in plain two-player co-op, always by the same amount, with equal seeds, with and without the fix of gap 1. Not identified.
- Vehicle field +708 differs now and then between untouched copies (6 of 59 snapshots, seeds equal) and is equal again later. On characters the same field is the mouth moving with the voice, so probably the same here; not checked.

## How to repeat this

From `scratch\bench`, copies started with `bench.ps1 up -Count 3 -Gentle -Mods 2962107814`. These scripts are not in git.

| Command | What it does |
|---|---|
| `uv run --no-project --with numpy python worldcmp.py` | compares the whole game state of all copies at the same tick; `sim` leaves out drawing and sound (lists at the top of the file) |
| `uv run --no-project python fresh.py mod=1 mission=1 ticks=40 locals=0:2` | starts a mission again and shows the player count in each header (gap 1); add `first` from the main menu |
| `uv run --no-project --with numpy python reload.py 3` | loads the checkpoint 3 times: does everybody play on, are the worlds equal |
| `uv run --no-project --with numpy python ckpt.py 3` | saves on all copies at the same tick, loads that save 3 times: does everybody really go back to it, are the worlds equal (stricter than `reload.py`) |
| `uv run --no-project --with numpy python skipmark.py` | skips a running opening cutscene by the host's skip marker; `restart` restarts the mission first |
| `uv run --no-project --with numpy python spawnmenu.py who=1,0` | presses D-pad down, A, RB, A on these copies: nothing may spawn, worlds equal (gap 2); `solo` for one offline copy, where something must spawn |
| `uv run --no-project --with numpy python chain.py 2` | ends missions on all copies at once and compares the next one (gap 5) |
| `uv run --no-project --with numpy python skip.py` | skipping an opening cutscene |
| `uv run --no-project python trace.py 5 "engine checkpoint"` | every client's tick queue during a reload |
| `uv run --no-project python ..\hsinv.py` | all engine functions the scripts of Cursed Halo and the stock maps use |

`worldcmp.hsall(ps, "(script line)")` runs a script line on all copies at the same tick, so the worlds stay equal. That was missing for testing the end of a mission.
