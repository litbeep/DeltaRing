# Test bench: hidden MCC instances, connected by command

Runs two or more copies of MCC on a Windows desktop that is never shown, and connects them in one LAN squad. No Nucleus Co-op,
no windows, no focus stealing, no sound, no rumble. Method borrowed from IronBlight-MP (`scripts/hidden-desktop.ps1`).

```
scratch\bench\bench.ps1 setup -Count 2      # once, and again after a game update: builds the game folders (171 MB each)
scratch\bench\bench.ps1 up -Count 2         # start and connect, about 45 s from cold; -Gentle keeps the PC usable while you play something else
scratch\bench\bench.ps1 up -Count 4 -Gentle -Mods 2962107814   # with a Workshop mod installed by Steam (ids, comma separated)
scratch\bench\bench.ps1 status              # JSON state of each copy
scratch\bench\bench.ps1 send 0 "state"      # one command to copy 0
scratch\bench\bench.ps1 shot -Tag name      # pictures in scratch\bench\shots
scratch\bench\bench.ps1 down                # stops only what `up` started
```

Run the scripts with `powershell -NoProfile -ExecutionPolicy Bypass -File`. `up` installs `build\WTSAPI32.dll` into the bench copies only,
so the loop is: `scratch\build.cmd` (builds and runs the tests), `down`, `up`. Logs: `scratch\bench\inst\N\MCC\Binaries\Win64\alpha_ring_info.log`; the last five starts are kept as `alpha_ring_info.1.log` (the newest) to `.5.log`.

## Commands inside the game
`src/bench/Bench.cpp` listens on 127.0.0.1:47700+N, one text command per line, one JSON line back. Commands run on the game thread.
- `state`: own id, network mode, squad session and members, LAN players, whether in a mission.
- `lan`: switch to LAN mode. `join xuid=<id>`: join a player from the LAN list.
- `pad buttons=A ms=120 lx= ly= rx= ry= lt= rt=`: virtual controller. `user=1` is the second player's.
- `split count=2`: two players on this copy in split-screen, each with a virtual controller (1 = back to one). At the menus only.
- `coop count=3`: overrides the Halo 1 player count, which is automatic otherwise (0 = automatic, 2 = leave the game alone, 3 or 4 = that many). Set it on every copy before the mission; without arguments it shows it.
- `h1`: what Halo 1's simulation holds: tick, players, bodies, positions, engine client number, tick queue, and the mod's tick channel (`link`).
- `hs (unit_kill (player0))`: runs one script line in the current Halo 1 mission, also the map's own scripts such as `(cutscene_map)`. For one copy only: the others don't hear of it, so online the worlds drift apart.
- `net delay=60 jitter=20 loss=2`: this copy's outgoing traffic gets late (ms, one way) and lossy (percent); `net delay=0` ends it. `net.py` does it on all copies. `src/bench/NetSim.h`
- `engine exit|restart|checkpoint`: what the pause menu offers. The menu itself does not open on the hidden desktop. Send `exit` only in a mission: from the menu it is kept and breaks the next one.

`drive.py` plays a list of steps. First Halo 1 mission on Easy, from the main menu:
`uv run --no-project python scratch\bench\drive.py 0:A wait=2 0:DOWN 0:A wait=2 0:A wait=2 0:A ingame=25`

Halo 2 through the mission list (starts Cairo Station):
`... drive.py 0:A wait=2 0:DOWN 0:DOWN 0:A wait=2 0:DOWN 0:A wait=2.5 0:RB 0:RB 0:RB 0:RB wait=1 0:A ingame=25`

Quickstart works with three and four players too. If the host has a solo mission to resume, MCC asks first whether to lose it (`LEFT`, `A`); `h1coop.py` answers that by itself.
The mission list opens on the mission played last, so go `LEFT` nine times first (it stops at mission 1).

**Halo 1 co-op test:** `h1coop.py` starts a chosen mission, prints one line per second, and at the end compares the
random seed and all player positions of the copies every 150 ticks. Equal lines mean equal worlds. It also prints how far each player walked: with `move=` on one copy only, only that player should. From `scratch\bench`:
```
uv run --no-project python h1coop.py mission=7 seconds=75 ticks=1600 move=0,1,2   # 3 copies, all walking and shooting
uv run --no-project python h1coop.py mission=7 seconds=80 ticks=1650 locals=0:2 move=0,0.1,1   # 2 copies, 3 players: two on copy 0 (0.1 is its second)
uv run --no-project python h1coop.py stock mission=7                              # plain two-player co-op with 2 copies
uv run --no-project python h1coop.py again mission=2                              # second mission in the same session, after `send 0 "engine exit"`
```

`mod=1` starts a mission of the first Workshop mod in the list, see the script's first lines. More scripts there: `sweep.py` plays many mission openings one after another and prints one line each,
`whichmap.py` tells which map file is really loaded (the `hs` command answers ok to anything), `sessions.py` follows the engine's own network session, `starts.py` starts one mission again and again on a bad line until a machine doesn't get in, `rejoin.py` connects copies again after "Connection interrupted".

**Dropouts and kart races:** `drop.py COPY how=kill|cut|freeze back=12` makes one copy crash, lose its line or stand still in a running mission and tells whether the others play on with equal worlds; `after.py 0,1` then loads the checkpoint and restarts.
`startloss.py 1` kills client 1 while the start waits for everybody. `kart.py first missions=8,9,10,11,12,13` plays Cursed Halo's races and prints who sits, how far they got and whether the worlds are equal. MCC's menu sometimes
swallows a button after an exit; "nobody was seated" at tick -1 only means the mission wasn't started.

**Resuming a mission:** `resume.py` saves on all copies at the same tick in a running mission, leaves, chooses "Resume" and compares the whole worlds. After a mission that was itself started with Resume the host lands in the main menu instead of the mission list: `from=main`. `reload` loads the checkpoint again right after the resume,
`out` starts from the menu, `mod=1` is the first Workshop mod (`mod=0` the stock campaign when mods are there), `expect=start` for cases in which the mission has to begin from its start. `coop count=N` on one client, sent in the menu, makes it unable to take the save.
`resume_drift.py` lets a client drift while the host waits, `fresh4.ps1` starts the copies afresh several times, `stacks.py PID` shows where the threads of a stuck copy are. Fields that differ in equal worlds are listed in `ckpt_noise.py`.

**Reverse pistol and hazards:** `gap89.py`, see the end of `SYNC_AUDIT.md`.

**Split-screen players in the lobby:** `guestrows.py 0:3 1:2` sets the players per copy at the menu and checks that every copy lists everybody's guests; then `shot` for the pictures (X opens the roster).

**The last player, and the skip button:** `gap67.py` and `skipbtn.py`, see there too. Y skips a cutscene. D-pad down on a copy opens the mod's spawn menu, which then takes all its input until B. Never run a map's `(wake SCRIPT)` twice: waking a script ends the `sleep_until` it stands in.

**A slow upload:** `net.py up=2000 buffer=200` limits what a copy sends (kbit/s, and the ms its router holds before it drops packets); `net` shows `full` (lost that way) and `bytes`. `slowline.py up=5000,2000` does it for the host only and prints how long repairs take and who stands still.

**Drifts and repairs:** `repair.py` makes copies drift (`cases=seed,erase,hostsave,clientsave,both,reload,restart`) and compares the whole worlds afterwards; `passes.py` finds the first field in which a repaired copy differs again; `edge.py`, `nextrepair.py` and `aim.py` test
rare moments. `respawned.py repair|resume` checks a player whose body differs between the two worlds, `ctl.py` the two handles behind that. A copy that was just repaired several times waits longer before the next repair, so leave a minute between long runs. `h1` shows `repairs` and `holding` under `link`.

**Missions with 3-4 players on one screen:** `regroup.py` plays mission openings on copies that are not connected (`bench.ps1 up -Count 3 -NoJoin`), one mission per copy side by side, and prints how far each player is from the nearest other one.
```
uv run --no-project python regroup.py missions=3,5,6 players=4 seconds=70
uv run --no-project python regroup.py missions=4,9,10 seconds=55 "hs=4:(cutscene_map)/9:(cutscene_captain)/10:(x70_bridge)"   # and a later cutscene
```
**Leaving a dropship, and videos:** `fileout.py seconds=60` (started before the mission) prints for each player when the climb out starts and ends, from which seat, and every jump of the body. `record.ps1 -Out DIR -Index 0 -Seconds 9` records a copy's window, `record.py DIR OUT.mp4 slow=2` makes the video.

## How the copies are kept apart
All of it is off unless `DR_BENCH_PORT` is set, which only `bench.ps1` does.

| What | How | Without it |
|---|---|---|
| Settings and saves | own `profile\N`; the mod redirects Windows' known folders | copies overwrite your real `LocalLow\MCC` |
| Network | copy N only uses 127.0.0.(N+2) | MCC's LAN discovery port (UDP 7551) goes to the first copy only; firewall prompts |
| Player identity | `xlive64.dll` from the Nucleus handler, own Steam id per profile | every copy signs in as this PC's real Xbox account |
| Single-instance lock | the mod closes the `Chelankenstein` mutex on its first frame | the second copy exits |
| `halo1\shaders` | copied per instance, not linked | the second copy fails to set up graphics and crashes when a mission loads |
| Installed content | `depots.txt` / `DLC.txt` from the Steam manifest | "Missing content" when starting a mission |

It still needs files from `C:\NucleusCoop` (Steam emulator, identity stub) and `%USERPROFILE%\NucleusCoop\PlayerN` (seed profiles), but never runs Nucleus.

## Limits
- LAN only, with simulated lag and loss (`net`). It does not test NAT or real Steam/Xbox sessions.
- MCC refuses to start a second time while your own copy runs, so close MCC before `up`. Afterwards you can play normally.
- Each copy uses 2-3 GB of RAM. Close IDA first if memory is short, or start with `-Gentle`: three copies then fit next to a 14 GB game on 32 GB.
- Four copies at most. The fourth has no Nucleus profile; `setup` makes it from the first with the next Steam id.
- `up` retries a copy that crashes while starting (seen three times: probably an MCC timing bug near exe+0xA283C0).
- A copy now and then ends by itself some seconds after a log line with `ucrtbase.dll+0x2FB25`: MCC's own reader of web reply headers (exe+0x266C570) runs past the end of the text. No mod function is involved; start the copies again.

## The menu crash (`ucrtbase.dll+0xA527E`, 0xC0000409)
MCC keeps connecting to `wss://rta.xboxlive.com/connect` in the menu, with its built-in libHttpClient. That starts a thread for the connection (`exe+0x26701C0`) and stores it in the
websocket object a few microseconds later. If the connection fails in between, the cleanup (`0x2673860`) sees no thread to wait for, and destroying the object (`0x26748A0`) ends the game with
`terminate()`. The bench is prone to it because it blocks the internet, so every attempt fails about 0.5 ms after the thread starts. The mod didn't cause it: a build from before the lobby lists does it too.
`src/mcc/WebsocketRace.cpp` makes the cleanup wait until the thread is stored, on MCC 1.3528.0.0 only.

## The startup crash this uncovered
47 of the 50 crash reports in the real `LocalLow\MCC\Saved\Crashes` (Sept 4-12) are one bug in the mod: MinHook lists all threads for every hook, that
Windows call goes through `NtMapViewOfSection`, and MCC's `chrome_elf.dll` redirects it a moment before the redirect works. `src/hook/ThreadSnapshot.cpp`
lists threads another way. This fix applies to normal play too, once a build with it is deployed.
