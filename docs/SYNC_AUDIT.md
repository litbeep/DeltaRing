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
3. **FIXED after the audit (2026-12-26), see *Fix* below: nothing happened after a drift** - bench. The first difference was written to the log and that was all: nobody was told, and the game went on in two worlds.
   - *It was worse than this audit first said.* Loading a checkpoint does **not** repair a drift: the random seed isn't part of a save, so the worlds part again at once. And a save after a drift could freeze everybody for good:
     each save, load and restart takes a place in the host's tick stream, and a client only gets past it when its own world asks for the same thing. If only the host saved, all three copies stood still; if only the client saved, it lost a tick and later loaded another world.
   - *Fix:* the client that differs stops, says so on screen, fetches the host's world and checkpoint (100 to 800 KB) and goes on from there; the others play on. How it works: "Repairing a drift" in `ONLINE_COOP.md`.
   - *Test (3 copies, Cursed Halo missions 1 and 7):* only the seed changed, all enemies gone on one copy, only the host or only the client saved, two clients at once, checkpoint, restart or next mission during the repair: back in the same world, whole game state equal, after a standstill of 0.3 to 1.6 s
     for that client (1.4 to 5 s with 160 ms round trip and 5 % loss). Everybody keeps their own body, weapon and aim, also with two players on one PC. Line dead for 4.5 s in the middle: repaired. Host's line dead for 10 s: gives up after 8 s, repaired 10 s later. Client killed during the repair: the others wait 3 s and play on.
     Healthy play is left alone: 10,800 ticks, no false alarm.
   - *Values the game keeps outside the saved state,* found because a repaired copy drifted again: the random seed, and the tick at which a script's sound ends, which is written into the sound's own map data (`0xB32F00`). Without the second one, 3 of 3 repairs after a long drift in the opening battle failed again within 4 s; with it 0 of 9.
   - *Slow upload (2026-12-27):* with 2 Mbit/s everybody stood still for up to 2.8 s, and three clients at once gave up. Now the others play on, and all three are back after 7 to 10 s. Two crashes of the repaired client are fixed as well: the host restarting at the same moment, and a player whose body differs between the two worlds
     (they had died in one of them, or came back after a dropout). Details: "Repairing a drift" in `ONLINE_COOP.md`.
   - *Left:* plain two-player co-op uses the engine's own channel and has neither check nor repair. A difference that never touches the random numbers isn't noticed. After three repairs in a row the client waits longer each time, up to a minute. Not tested: four machines, the real internet.
4. **FIXED after the audit (2026-12-26), see *Fix* below: a mission couldn't be resumed with 3 or more machines** - bench. "Resume" said "Too many players", like Quickstart, so leaving halfway through meant starting that mission again. The missions are long.
   - *It was worse than this audit first said.* With that limit (`0x4B27ED`) raised, MCC asks "Resuming a co-op campaign will return you to the beginning of the mission instead of the most recent checkpoint": the game never resumes a co-op checkpoint, with two machines neither.
     Its record of what to resume isn't even updated by co-op play, so it can start another mission than the one that was left.
   - *Fix:* every machine writes its own co-op save at each checkpoint, and "Resume" starts that mission and puts the save in place on all machines at the same tick. How it works: "Resuming a mission" in `ONLINE_COOP.md`. Quickstart takes 3 and 4 players now, too.
   - *Test (whole game state compared, seeds equal):* 2, 3 and 4 machines, 2 machines with 3 players, Cursed Halo missions 1 and 8 (four players driving in two karts), after going on to the next mission, after restarting MCC, after a solo mission in between, with a file that a client had written, with 160 ms round trip and 5 % loss.
     Everybody is back at the tick of the checkpoint, the worlds are still equal 300 to 1300 ticks later, and "last checkpoint" right after the resume works. Eight in a row with four machines.
     Faults: a client that can't take the save (after 45 s the mission goes on from its beginning), the same client killed meanwhile (the others go on 10 s later), a client that keeps drifting while the host waits, a damaged file (MCC's own dialog), one player less (the save for that number, or the beginning and a notice). Solo "Resume" is unchanged.
   - *Left:* the number of players has to be the same as at the checkpoint; friends may swap bodies and weapons. No resume for split screen without a second machine, nor for Halo 2.
5. **FIXED after the audit (2026-12-26), see *Fix* below: going on to the next mission crashed, froze or ended the session** - bench. There were two causes: a patch of the mod, and a bug of the original game.
   - *Cause 1, a patch inherited from AlphaRing* (`0x85428`, "temporarily fix freezing the game after a level is completed", 2024): it removes the game's test whether a level is loaded. Split screen on one PC needs that, or it freezes when a level ends (bench: still true).
     Online the game then loads the next mission before the Anniversary engine has unloaded the last level. Three things came from it, all gone without the patch and with the whole mod off:
     mission 4 to 5 crashed every time (the late unload closes the new map's file, and mission 5 loads another level section in its first second); a PC with Anniversary graphics froze for good (the loading and the drawing thread wait for each other), 5 of 5 on the stock maps;
     and after every second mission everybody was back in the menu, which this audit first listed as a bug of the original game.
   - *Cause 2, a bug of the original game, at random:* MCC draws its interface (Scaleform) through one deferred D3D11 context, which only one thread may use at a time. The UI thread draws into it (`0x65C220`), a render thread submits it (`0x890E08`), and
     whatever thread loads a texture fills it through the same context, without a lock. Memory gets overwritten, so the crash lands anywhere, often in the NVIDIA driver. With every hook and patch of the mod off it still crashes at the first change of mission when each texture load is held
     open 3 ms longer; at normal speed it is probably rare without the mod. This fits the first crashes seen (3 of 6 changes, always the host).
   - *Fix 1:* the patch goes in for offline missions only (`src/mcc/module/entry/halo1/nextmission.cpp`, from the hook on the start of a mission).
   - *Fix 2:* `src/mcc/MenuRenderLock.cpp`: one lock around the nine functions that use the context. Checked by watching every call on it: 10.4 million, none without the lock, longest wait 0.16 ms. A first version without the UI thread still crashed in 3 of about 16 changes.
   - *Test:* six changes in a row in one session (mission 1 to 7) with equal seeds. Single changes, each followed by a switch of the level section: Cursed Halo with four busy processor cores 10 of 10, stock maps with one PC in Anniversary graphics 4 of 4, two PCs with three players 2 of 2,
     three PCs 2 of 2. Restarting before and after a change, and leaving, work. Offline mission 4 to 5 with 1, 2 and 4 players works.
     After a change 24 to 28 words of the "start" block differ between host and client. The same words differ with the whole mod off, and nothing else grew apart over 1500 ticks.
   - *Left:* all changes were made with `(game_won)` from the bench, a few seconds into a mission, not at a real end. Four machines not tested.
6. **FIXED after the audit (2026-12-27), see *Fix* below: two scripts wait for a second living player** - bench. The end of The Silent Cartographer needs a player in both front seats of the Pelican, and `main_wave` in Cursed Halo's last level (zuh) starts the next wave only while `player1` is alive.
   The mod lets the others play on after a dropout, and the player count stays, so somebody left alone couldn't finish either one. Two who are left could: `(players)` lists only those with a body.
   - *Fix:* for the last player left after a dropout, either front seat counts as both, and the missing second player counts as alive on that one map (`halo1/dropout.cpp`, "When a machine drops out" in `ONLINE_COOP.md`).
   - *Test:* two machines, client killed (last level with the old DLL: three machines, two killed). Old DLL: still waiting 70 s after the survivor sat down, and 45 s after the wave. New DLL: goes on within 2 s, The Silent Cartographer up to the next mission, the last level to its end (4 of 5 runs, for the fifth see *Left*).
     Four machines, two killed: the last level ends for both that are left, seeds equal. Nobody gone: one player in the Pelican still waits, the last level ends as before.
   - *Left:* in one of the five runs of the last level the survivor's game crashed in the NVIDIA driver while the finished mission closed (`nvwgf2umx.dll+0x700263`). Not seen again, cause unknown.
7. **FIXED after the audit (2026-12-27), see *Fix* below: only the host's skip button worked** - bench. This audit first said that client 1's counts too. It hardly ever does: its press is in one message, and the next message clears it, mostly before the host looks (0 of 11 presses). Machines 3 and 4 and second players had no way at all.
   - *Fix:* clients count the presses of all their players and send the count with their confirmations ("Skipping a cutscene" in `ONLINE_COOP.md`).
   - *Test (real button presses, whole worlds equal after each skip):* three machines 5 of 5 presses each, four machines 2 of 2 for each client, two machines with two players each 3 of 3 for all four, with 160 ms round trip and 5 % loss 4 of 4 for both clients.
   - *Plain two-player co-op* uses the engine's own message: the client now repeats the press for 0.1 s and the host keeps it for 0.1 s. Client before: 0 of 5. After: 5 of 5, with 160 ms round trip and 5 % loss 10 of 10, held for 1.2 s on that line 3 of 3, worlds equal.
     Keeping it on the host alone worked on a clean line but 0 of 12 times on the bad one.
   - *Left:* the space bar wasn't tested.
8. **FIXED after the audit (2026-12-27), see *Fix* below: the reverse pistol turned everybody's view over** - bench for the script function, code for the weapon. While `player0` or `player1` holds it, `reverse_pistol_update` calls `player0_look_invert_pitch`, on every machine: all three copies had their look setting inverted, not just the holder's. Nothing happens when players 3 or 4 hold it.
   The function also saves the setting to the player's profile (code). If the mission ends or the game closes while someone holds the weapon, the setting stays (seen after a change of mission), and the next map takes it for the normal one. The worlds stay equal.
   - *Fix:* that script's call is dropped, so the setting is neither changed nor saved. Instead every machine turns the look over for those of its own players who have the weapon in hand (`halo1/reversepistol.cpp`, "The reverse pistol" in `ONLINE_COOP.md`).
   - *Test (whole missions' script, real stick input):* four machines, two machines with three players, two machines: only the holder's view goes the other way, player 3 and 4 included, and it is normal again without the weapon. Mission ended while somebody held it: normal in the next one
     (old DLL: all three copies inverted and saved). `(player0_look_invert_pitch 1)` from anywhere else still works.
   - *Left:* a profile that already got stuck stays inverted until its owner changes the look setting in MCC.
9. **FIXED after the audit (2026-12-27), see *Fix* below: scripts that know two players** - code, partly known before. The generator overload in Two Betrayals (3 times) hurts only `player0` and `player1`. In the races, lightning shrinks only their kart and them, but takes the controls from all four for 5 s; the lower health (70) is set for two.
   - *There were more than this audit first said:* the beam emitters (Halo), the shaft (The Silent Cartographer), the falls (The Library), the ovens and the lift (The Maw) and the burning trap (Pillar of Autumn) test and hurt only the two as well, in the stock maps too.
   - *Fix:* what a script does to player 2 reaches players 3 and 4: damage, size and health, and a volume test hurts exactly those who stand in it (`halo1/hazards.cpp`, "Hazards" in `ONLINE_COOP.md`). The lightning shrinks the second kart too.
   - *Test:* generator, emitter, health and lightning, each with the old DLL (player 3 untouched) and with four machines (all reached; the emitter only who stands in it); The Library's fall script kills player 3 alone. Seeds equal, no `DESYNC`. The other volumes use the same two functions and were not run one by one.
   - *Left:* the passenger of Johnson's taxi (Assault on the Control Room, Cursed Halo) dies at the end of the ride only as player 1 or 2. In Two Betrayals `kill_box_1` kills only player 1; the map names that player twice.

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

- `kill_box_1` in Two Betrayals hurts `player0` twice and `player1` never (code).

## Not covered

- Missions 4 to 17 only by reading scripts in this audit (their openings were compared by seed and position before). Whole missions, and bosses, vehicles and fights with the full comparison.
- In mission 2 with a split-screen host, 53 to 59 words of a block that wasn't identified (allocated at `0xCABF40`) differ between the host and both clients. The seeds stayed equal. Probably per-view data, not checked.
- Four machines (three were used, with up to four players), delay and loss during reloads, the real internet, different PCs.
- **A host that loads much more slowly than a client:** the engine's matchmaking wait ends after 20 s (`0x65F70`), and that client lands in the menu. Seen once on 2026-12-27 on a busy PC: the host needed 32 s longer. Not fixed.
- Joining late or rejoining after leaving, which isn't supported. A client dropping out while a checkpoint loads.
- Skulls and other difficulties. For gap 1 the host's skip marker was set by hand; the real button is Y (gap 7).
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
| `uv run --no-project --with numpy python stress5.py 0 first mod=1 missions=4,2,3 bsp=1` | one change from each of these missions, each followed by a switch to another level section; stops at the first crash (gap 5) |
| `uv run --no-project --with numpy python restart5.py mod=1` | restart, change, restart and leave, with section switches in between (gap 5) |
| `uv run --no-project --with numpy python repair.py cases=seed,erase,both` | makes copies drift in several ways and checks the repair (gap 3); all cases in its first lines, `quiet=200 move` for false alarms |
| `uv run --no-project --with numpy python passes.py passes=2 at=1300,1500,1700,1900,2260,2375` | does a repaired copy stay in step? Prints the first field that differs (gap 3) |
| `uv run --no-project --with numpy python edge.py nosave cut kill` | client without a save, line cut, client ended during a repair (gap 3) |
| `uv run --no-project --with numpy python nextrepair.py after=0.3` | the host goes on to the next mission while a client is being repaired (gap 3) |
| `uv run --no-project --with numpy python gap89.py pistol n=4` | gives each player the reverse pistol in turn and shows whose look is inverted and what is saved (gap 8); `aim` pushes the sticks, `hold win` ends the mission while it is held |
| `uv run --no-project --with numpy python gap89.py hazard volume=NAME at=0` | puts one of the map's volumes over a player and lets the map's script run (gap 9); `at=all wake=e7_c volume=pulse_1_trigger` is the first generator, `race` the lightning |
| `uv run --no-project --with numpy python gap67.py wave drop=1` | kills copies and lets the last level (`mod=1 mission=17`) run to its end (gap 6); `pelican` in The Silent Cartographer (`mission=4`), then `pelican watch drop=1` and `pelican watch seat`. Prints where the map's script stands |
| `uv run --no-project --with numpy python skipbtn.py who=0,0.1,1 times=3` | presses Y for each player during the opening cutscene (gap 7), `0.1` is the second player on copy 0 |
| `uv run --no-project --with numpy python tagcmp.py` | compares the map's own data in memory, where the game keeps a few running values |
| `uv run --no-project --with numpy python skip.py` | skipping an opening cutscene |
| `uv run --no-project python trace.py 5 "engine checkpoint"` | every client's tick queue during a reload |
| `uv run --no-project python ..\hsinv.py` | all engine functions the scripts of Cursed Halo and the stock maps use |

`worldcmp.hsall(ps, "(script line)")` runs a script line on all copies at the same tick, so the worlds stay equal. That was missing for testing the end of a mission.
