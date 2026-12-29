# Online campaign co-op with more than 2 players

Addresses are for MCC 1.3528.0.0. "Read" means read in the shipping binary, "measured" means seen on the [test bench](TEST_BENCH.md) or in logs.
Names of Halo 1 functions come from the symbols of the 2011 Xbox 360 Anniversary build.

**State:** in Halo CE three or four machines play one mission together, also in a Workshop campaign (tested with Cursed Halo Again), without any setting: they start at the same moment, every controller works, all simulate the same world, and they leave together. When a client's connection drops, the others play on. A mission that was left can be resumed from its last checkpoint.
Split-screen and online work together: two machines, one of them (either one) with two players on a shared screen, play with three, and both with two play with four. The missions keep players 3 and 4 with the group. Halo 2 is not working with 3 yet.
Everything was tested on one PC with hidden copies, with simulated lag and packet loss, but never over the real internet.

## How Halo CE co-op works (read)

It is lockstep: machines exchange only inputs ("ticks", 30 per second), and every machine simulates the whole world. Nothing else is synchronized.

- The host collects one tick at `0xAB14E0`, appends it at `0x58CF0` (every append goes through there, also the "state" ticks for checkpoint, restart and cutscenes) and sends it at `0x55F60`.
- Exactly **two** machines are built in: a tick holds two 48-byte player actions, the host stores one remote input and sends to one peer (`0x1BE96FC`), and a client answers to peer `1 - own id` (`0x56420`).
- The simulation itself is not limited to two: `0xAD0720` applies 16 action slots, selected by a bit mask. The player list (`0xACF1F0`) has 16 entries.
- One simulated tick (`0xAAF7D0`), the same on every machine: `0xAB1324` fills the slots, then `0xAB14E0` turns slots 0 and 1 into the tick record (host only), then `0xAD0720` applies the slots.
- A tick record is 108 bytes: 2 x 48 action, `+96` state (0 = normal tick), `+100` index (starts at 1, only grows until the DLL is unloaded), `+104` time.
- Client side: `0x554B0` receives and queues, `0x56770` runs once per frame and decides how many ticks may run, `0x57100` pops one, `0xAB1324` puts its actions into slots 0 and 1. With 16 or more ticks
  queued the client runs all of them in one frame; below that it speeds up by at most 5 %. State ticks leave the queue in `0x56770` or `0x56330`, not through `0x57100`.
- `0xA997B8` reads the local controllers once per frame. On a client the action goes to `0x2B226F8` and from there to `0x56420`, once per local player. That message also carries the client's
  confirmations. It always goes to peer `1 - own id`, so client 1's reaches the host even when the host's partner is another client. The host keeps only the newest action.
- The host waits up to 20 s at the start for the client-ready byte `0x2B2101B` (`0xAB07D8`), and pauses when its partner is 64 ticks behind.
- `0x67AB0` sets a co-op game up. It takes the last other machine in the session as the partner and hard-codes 2 players (`0x1B7B910`). Which client that is depends on who connects first.
- MCC's launch options are copied to `0x2B406C0` (in `0x939D0`, before the game's threads start): game mode at `+12` (1 = campaign), machine ids at `+96`, machine count at `+232`, players (32 bytes each: Xbox id, machine id, number)
  at `+240`, player count at `+752`. Own machine id at `+88`, host's at `+760` (0 on the host); these are the ids `network_send` takes. A second local player is not in these lists (measured).
  Every machine gets the same list, about 2 s before `0x67AB0` runs (measured).
- The host's flow control: `0x55F60` sets the byte `0x2E3B468` once per frame, and with 0 the next `0x56770` lets no tick run.
- The engine's own session (`0x2E3CE50`, transport at +48) exchanges numbered messages, repeated until confirmed. A client gets its number and leaves matchmaking (`0x65F70`, at most 20 s) with the
  host's welcome. Queued messages go out in two ways: `0x1D15B0` serves the partner every frame, and `0x3F2740` calls `0x1D13F0` every 100 ms, which serves **one** machine: the first in the list
  not served for 100 ms (`0x20DA80`).
- Leaving: the byte `0x2E3B824` starts the normal exit. The pause menu sets it, and on the partner the script does (`0x67AA0`) when the event `h1a2_coop_i_wanna_quit` arrives.
- `0xAC3484` creates the players: `0xACF984(a1, a2, local slot, a4)` once per player number. The local slot is a free one for the owned player (`0x1B7B4AC`) and -1 for the others. Any player given a free slot is local: the
  local player count (players globals `+0xB4`) goes up, and the number of views, the HUDs and the controllers follow it. It runs on the same thread as the network transport (`0x20E3B0`, measured).
- `0xC85DC8` puts the action of local slot N into action slot N with its mask bit, on every machine, before `0xAB1324` runs.
- `0x2EA74F8` is the simulation's random seed. If two machines have the same seed at the same tick, their worlds match.

## What the mod does

`src/mcc/online/TickLink.h` is the protocol: unreliable packets on MCC network channel 1102, the client confirms the next tick it needs and sends its input along, the host repeats what is unconfirmed. No engine code, tested by
`tests/tick_link_test.cpp`. `src/mcc/module/entry/halo1/online.cpp` is the engine side, `src/mcc/online/Online.cpp` holds the setting and the lobby limits.
`src/mcc/online/Roster.h` is how the machines agree on the number of players (`tests/roster_test.cpp`).

- **Lost packets:** a tick is 784 bytes with 16 players, but hardly changes from one to the next, so a packet carries only the bytes that differ from the tick before. That leaves room to repeat up to 4 unconfirmed ticks with every
  new one, and a single lost packet goes unnoticed. When all of them are lost, the host sends again after the measured round trip plus a margin (100 to 500 ms) instead of always 500 ms, and waits longer each time nothing comes back.
- **Lobby:** the campaign's player limits (database behind `0x4000C40`), the group check of the mission list (MCC `0x513844`) and that of Resume and Quickstart (`0x4B27ED`) go from 2 to 4.
- **Player count:** each client reports how many play on it (the split-screen player count) to the host as soon as the launch options are there, on the same channel. When all have reported, the host proposes a table, and commits it
  when every client has confirmed it. Only the host commits, once per load. Takes about 0.3 s on the bench, 2 s before the players are created. Four players at most; more are left out in machine order.
  With a total of 2, outside the campaign and offline the game is left alone.
- **Saves:** the engine writes the player count into the header of the game state while the map loads (`0xACD668`, `*(0x2B259D8)+292`), often before the machines have agreed, and refuses a save whose count isn't the live one
  (`0xACDDC4`). The mod corrects the header when it raises the count at player creation. Without that, "last checkpoint", everybody dead or a skipped cutscene restarted the mission on some machines only.
- **When the table is late:** the host waits up to 5 s at player creation, if anyone may have a second player or a client has spoken, and then commits one player per machine. A client that has heard the host waits up to 15 s and then
  leaves the mission, because playing with another count than the host would only drift apart. A client that never heard the host plays without its second player.
- **Player numbers and owner:** a machine's first player has its engine client number, as in the stock game. Second players ("guests" in the code) get the numbers after those, in machine order, and are created with a local slot.
- **Split screen:** the engine's online setup turns the renderer's split screen off (`0x2E3B821`); the mod turns it on again when this machine has a guest. Hot join and the 3-4 player Anniversary mode stay off online: both count
  players on this screen from the total player count (`0x1B7B910`).
- **Input:** every client sends a list of (player number, 48-byte action) with each confirmation. A sequence number keeps an overtaken packet from bringing back an old action. The list has one entry
  per player on that machine; the host refuses numbers that are not that machine's.
- **Host:** moves its own guest's action from the local slot to the slot of its player number, puts each client's action into the slot of its player number after `0xAB1324`, records every tick with the slots of players 2 and 3 attached, and sends it to each client. All ticks are kept (85 MB per hour), so a machine
  can join late.
- **Clients (all of them):** get ticks fed into the engine's own queue before `0x56770`, at most 30 per frame. The queue's records have no room for players 2 and 3, so their actions wait in a list by tick index until `0x57100` takes that
  tick. The host's own tick messages hold two players only and are dropped (`0x554B0`, message id at `0x1B7AA68`).
- **`0x56420`** keeps running on client 1, because the host's flow control and its wait at the start depend on it. Clients 2 and up skip it: `1 - 2` is not a valid peer.
- **Skipping a cutscene:** only the host decides. In `0x56770`, on a frame with a new tick, it looks for its own first controller's Y or space (`0xAD94C0` byte +29, `0xAD9114` key 72), or for client 1's press in the byte `0x1BA3A38`, and queues state tick 14 if the cutscene can be skipped.
  Client 1's message carries a press only once, and the next message clears the byte, mostly before the host looks (30 times a second). So every client counts the presses of all its players and sends the count (modulo 16) in the upper half of its confirmation's flags. The host sets the byte for up to 0.1 s
  when the count changes, or when its own second player presses. For 0.5 s after a skip further presses are dropped, so that one press never skips two cutscenes.
  Plain two-player co-op has no such channel, so there the engine's own message is helped along: the client repeats a press for 0.1 s (it clears `0x2EAE0C7`, the engine's "was already down"), because a message that is lost or overtaken by a newer one counts for nothing,
  and the host keeps the byte for 0.1 s after a message that had it. The 0.5 s apply there too.
- **Start:** a third machine finishes matchmaking about 4 s after the host has started and misses the script event `Request_StartGame`. The mod fires it there (`0x5DAE0` gives the id, `0x189120` fires it).
  Each client reports when its mission has loaded. Until all have, the host takes the engine's client-ready byte back every frame, so the engine's own wait (at most 20 s) covers every machine. Only at the first start of a load:
  after a restart or checkpoint a slower machine catches up instead.
- **Fourth machine:** because of that `0x1D13F0` only the first of two late machines was ever served; the other never got its welcome and ended the session for everybody after 20 s (5 of 5 starts). The mod repeats the call until
  everybody waiting is served. All four are ready about 1 s after the host; the third machine no longer needs 4 s either.
- **Joining on a bad line:** three engine faults kept a machine out in 1 of 12 starts with 6 % packet loss, all machines at once with 10 %. The mod repairs them with two or more machines, each side for itself:
  - *Old packets.* MCC keeps packets nobody has read, so a mission first receives what was left of the one before, handshakes included. The engine numbers its connections (`0x2E3C13C`) from 1 again in every mission and ignores a
    call with a lower number than the last one it saw. Now the numbers only grow. The mod also drops leftovers on its own channel, where an old "ready" made the host start too early.
  - *Impatience.* The handshake (`0x23B570` receives, `0x23B2F0` sends) gives up after five packets in 2.5 s and is tried again 10 s later. A machine that is loading its map answers late, so the mod keeps a call going for 30 s.
  - *Forgotten answers.* The request to join and its answer are repeated when their packet is lost. The connection (280 bytes each, list at transport `+16`, count `+24`) notes that packet's number at `+198`, but a keepalive, sent after
    500 ms, overwrites it (in `0x20E3B0`), and once the keepalive arrives, the lost answer counts as delivered. The mod puts the number back.
- **Falling behind:** a client that had caught up and is then 64 ticks behind pauses the host, as the engine does for client 1. The host gives up on one that makes no progress for 10 s, or is silent for 5 s.
- **Leaving:** while the host leaves it repeats that to every client, and they set their own exit byte. The engine's event is sent once and sometimes missed one of two clients, which then stayed for about 15 s.
  A client that hears nothing from the host for 20 s leaves too; the engine didn't always notice that the host was gone and left clients in a frozen mission.
- **Drift check:** each tick carries the host's random seed. The first difference is logged as `[CT] DESYNC` with the tick, and the client is repaired, see "Repairing a drift".
- **Spawning and scripts:** the spawn menu, the Spawn window and the Engine window's "Execute HaloScript" are off in online Halo CE missions (`Splitscreen::OnlineMission`), because either would change the world on one PC only.
  The player menu keeps its MY HUD page, which only changes drawing. The bench's `hs` command still works; run it on every copy at the same tick (`worldcmp.hsall`).

Simulated, 40 s late join: caught up in 1 to 5 s with up to 5 % packet loss and 40 to 300 ms round trip, then 7 to 33 kB/s per machine (measured with 4 players at most). With 16 players on four copies the host sent about 150 kB/s in all, 120 ms round trip; at up to 10 % loss no client stood still for more than 0.1 s.

**Upload the host needs** (measured with four machines, 80 ms round trip): 1.7 Mbit/s for play alone. About 0.7 of that is the engine's own channel to client 1, which ends when the host takes over from the engine (see "When a machine drops out").

**The way to the other PCs** (read, not run over the internet): MCC sends through `simplenetworklibrary-x64-release.dll` (WebRTC data channels, STUN and TURN). LAN and online sessions share the send function (`0xE9FA4` there; MCC's check before it is `0x474244`), with the same size limits and the channel
as a plain number. Only the way a connection is set up differs.

MCC's `network_send` is the unreliable call (at most 1196 bytes), `network_send_direct` the reliable one (at most 15360). The last argument of all three calls is a channel number; the engine uses 1002 and 1009, MCC 103.
Packets on a channel nobody reads pile up in memory, so the mod only sends to machines that spoke first.

## Split-screen players in the lobby lists (`src/mcc/online/GuestRows.cpp`, `src/mcc/online/GuestShare.h`)

MCC lists one player per PC. The mod adds a row under each of them for every guest on that PC, "Player1 (2)", with the controller icon when the guest has a controller. MCC's own list and the squad are not touched, because
everything else (player count, Resume) counts a squad member as one PC.

- **Roster panel** (X, and beside the mission list): the rows on screen are made from a vector that the function table at MCC `0x327EE48` returns (`[1]`, `0x1FAA5C`). The hook returns a copy with the guests' rows in it. A row is 264 bytes: type `+0`
  (0 = this PC's own player), Xbox id `+8`, name `+16`, crown `+120`, "no options" `+126`, voice `+128..130`, input icon `+256` (1 keyboard, 2 controller). Emblem, nameplate and service tag stay the owner's.
- **Input icons:** most screens hide them, also MCC's own. With guests in the list `0xAF0974` always gets "show".
- **Waiting lobby** (the screen of everybody who isn't the leader): `0x4E417C` fills it from `0x24871C`, one 80-byte member per PC. The hook adds the guests with MCC's own `0x2663F4`, only for callers in that screen's code. The screen sorts by the member's PC (`0x3A1040`),
  then by name backwards (`0x30C12C`); both are hooked so that guests come after their owner. Selecting a guest shows "No options" (`0x4E707C`), since the player page would offer a friend request to an account that doesn't exist.
- **A guest's id** is the player's slot in the bits from 52 up plus the owner's Xbox id, as MCC numbers guests itself.
- **Other PCs' guests:** a 24-byte packet on channel 1103 (count, who has a controller, Xbox id), to the squad's network ids from `halonetworklayer` ordinal 109. Sent when something changes, repeated with growing pauses (0.5 to 60 s) until confirmed, then every 10 s.
  A squad without guests sends nothing. `tests/guest_share_test.cpp`
- Changes show at once: the hook on the party's per-frame update (`0x246070`) announces them like a new member (`0x24E4B0`, `0x2669D4`).
- At most 16 rows. Tested on the bench with 1 to 4 PCs and up to 4 players each, 30 % packet loss, a PC that disappears, a PC without this feature, and before and after missions. Not in the loading screen's list, and off in the Windows Store version.

## Repairing a drift (`src/mcc/module/entry/halo1/repair.cpp`, `src/mcc/online/WorldLink.h`)
A client whose random seed differs from the host's never gets back by itself; loading a checkpoint doesn't help either, because the seed isn't in it. So it takes over the host's world:

1. It stops simulating, keeps the ticks that arrive, and asks the host (notice on screen: "Out of sync with the host. Repairing...").
2. The host copies its state (6 MB), the last checkpoint and the values below at the start of a frame, packs them with Windows' own compressor and sends them in small pieces on channel 1102, at most 400 KB/s for all clients together. It plays on with the others. In the first second after a start or restart it waits: nobody has a body yet.
3. The client puts its own part back in, loads the world as if it were a checkpoint, throws away the ticks before it and plays the rest quickly ("Back in sync.").

- **The machine's own part of the state:** machine id (save header +312, game globals +24), who its players are (player record +27 and +132 to 207, first 232 bytes of the local player globals), aim, chosen weapon and grenade (596 bytes at `*(0x2D8FE70)`).
- **A slow upload:** each client's pieces have their own speed. It grows until they arrive later than the line's own delay explains, then falls to half of what arrived, so the ticks don't wait behind them. With 2 Mbit/s one client is back after 5 to 7 s, and the others stand still for 0.2 s at most.
  The host doesn't wait for a client under repair, and its player stands still meanwhile. Only when all clients are being repaired does the host wait for them. The first repair of client 1 makes the host take over from the engine, which would wait for it.
- **The body a player steers** is named twice in the player control block (`+0x170` by `0xA9AC24`, `+0x10` by `0xA9AB60`), and the engine always sets both. With only the first set, a player whose body in the loaded world is another one stood still, or the game crashed a frame later (`0xB0D682`). Resuming had the same fault.
- **The death counter** (`players` +0x6FE) isn't repaired: the engine keeps the higher count across every load (`0xBBBBA8`, from `0x29AF290`, outside the state). A player who died only on the drifted machine keeps that death there. The seeds stayed equal; what else reads the counter in the campaign wasn't checked.
- **Outside the state, but the simulation uses it:** the random seed; the requests for save, load and restart (`0x2B23700`); the end tick of sounds started by scripts, kept in the sound tags (+144, handle +148); the number of the last object search (`0x1C4216C`), which objects remember.
- **State ticks** (1 level section, 5 save, 7 load, 9 restart, 10 menu level) only go away when the client's own world asks for the same. After a drift it may not: the client gets repaired, and while it can't be, saves are dropped and the others followed. Otherwise everybody would freeze.
- **Missions:** halo1.dll stays loaded from one to the next, and nothing in the stream says that one ended. A new one is noticed by the map name in the save header. If the host is already in a mission the client has never been in, the client ends its own and is repaired in the next one.
- **Giving up:** when nothing has arrived for 8 s, or after 30 s in all, the client plays on out of step and tries again after 10 s, then 20 s, up to a minute ("Out of sync with the host. Restart the mission to fix it."). Three repairs in a row are quick (3 s apart), then the same growing wait.
- **Log:** `[DR]` lines on both sides; `[DR] applied T=...` is a finished repair.
- **Not covered:** plain two-player co-op (engine's own channel, no check there); differences that never reach the random numbers.

## Resuming a mission (`src/mcc/module/entry/halo1/resume.cpp`, `src/mcc/online/CoopSave.cpp`, `src/mcc/online/ResumeMenu.cpp`)
MCC never resumes a co-op checkpoint: "Resume" starts the mission over, with 2 machines too, and refuses 3 (limit at MCC `0x4B27ED`, shared with Quickstart, now 4). `autosave_Halo1.bin` is no help, because the next mission anybody starts overwrites it. So the mod keeps its own saves:

- **Files:** `alpha_ring_coop_halo1_<campaign>_<players>p.sav` next to the DLL, 100 to 400 KB. One per campaign and number of players, so an evening with three doesn't cost the save of four. Every machine writes them, because anybody may host next time.
  Written at every checkpoint of a campaign mission with 2 or more machines (state tick 5). Only some missions save at their start, so the world at tick 30 counts too when the mission was reached from the one before. Contents: the state, the script sound ends, the random seed, the search counter, and mission, difficulty and skulls. Checksums; a damaged file counts as none.
- **Menu:** in an online squad, "Resume" on the Halo CE page (`0x4B139C` is it there, `0x32C57C` pressed, `0x4B1930` checks, `0x4B21E8` launches) starts the save's mission with its difficulty and skulls. Without a usable save MCC does what it always did.
- **The save reaches everybody:** at every mission start each client asks the host for one (same protocol as the repair, own magic number). A host that isn't resuming says no within 0.2 s, before the first tick.
- **All or none:** a client that has the save unpacked and checked says so. The host loads (from tick 15 on) once every machine has, except those that dropped out. If that takes 45 s, or the number of players is another one and there is no save for it, the mission goes on from its beginning and a notice says why.
- **Same tick:** a load is a state tick 7. The host marks this one in the record's unused action bytes; a client that finds the mark asks for the load itself, because nothing else would. Right before the engine loads, each machine puts the save in place with its own part patched in, and afterwards sets what the state doesn't hold, as after a repair.
  With two machines the record travels in the engine's own message, which carries **only 16 bits of the first field**; a longer mark arrived cut and the client stood still.
- **Dropped-out machines** are counted by network id. The engine's client numbers don't follow the order of the machine list, and one machine can have two players.
- **Log:** `[RS]` the resume, `[CS]` the files. `h1` on the bench shows `resume` under `link`: 1 waiting or asking, 2 save ready, 3 loading, 4 loaded, 5 given up.
- **Not covered:** another number of players than at the checkpoint (the engine refuses such a state); who is player 2 or 3 depends on who connects first; split screen without a second machine; Halo 2; MCC from the Windows Store.

## Going on to the next mission (`src/mcc/module/entry/halo1/nextmission.cpp`, `src/mcc/MenuRenderLock.cpp`)
Halo CE runs no game frames while no level is loaded (`0x85428`). Split screen on one PC freezes at the end of a level with that test, so AlphaRing removes it; online it has to stay, or the next mission is loaded before the last one is gone (crash, freeze, or back to the menu).
The mod now removes it for offline missions only. Separately, MCC's menus and loading screens use one graphics context from several threads without a lock; now they share one. Evidence: gap 5 in `SYNC_AUDIT.md`.

## When a machine drops out (`online.cpp`, `src/mcc/module/entry/halo1/dropout.cpp`)
In the stock game the mission ends for everybody. Now, for a client that crashes or loses its line:

| Silent for | What happens |
|---|---|
| 1 s | its players stand still instead of walking on |
| about 2 s | the host pauses (64 ticks behind) |
| 5 s | the host stops waiting: about 3 s of standstill in all |
| 10 s | its players leave the world, so scripts that wait for all players don't wait for them |
| back within about 14 s | it catches up and its players come back beside a teammate |
| longer | its own game ends; the others play on, also after a checkpoint or restart, down to the host alone |

With just two machines and one player each, the mod's channel isn't used and the engine notices the loss itself: 12 to 14 s of standstill, then the host plays on.

- **The engine's part.** Every machine runs `0x55C40` when it loses any other; it sets the exit byte `0x2EA32E9` and reason 8. The host ignores it, a client does while it still has the host. The host's tick recording also stops without its
  partner (`0x55E70`) and its flow byte waits for client 1's confirmations (`0x55F60`), so from the first loss on, or 5 s of silence, the host takes both over (`s_takeover`).
- **The banner "Connection lost. You will be disconnected in N seconds"** comes from the engine's HUD script (event `uiConnectionTimeot`, fired by `0x3F2740` while the partner is silent; time 0 takes it off). The engine only sends the 0 when the partner answers again, so after a real loss the last number stayed on screen for good. `ClearLostBanner` in `online.cpp` sends it once the connection is gone.
- **Same tick everywhere.** Only the host decides who is gone, and writes it into each tick (mask bits 8-11). `dropout.cpp` acts on that and on the simulation alone: it removes the body as hot join does, blocks the respawn, and when nobody else is alive
  it lets the body die instead, so that the game's own "everybody is dead" loads the checkpoint.
- **A host that stood still** (loading, a hitch) doesn't blame the others: the time is added to their clocks, except for 1 s.
- **Lost while the mission starts:** the engine's own wait of 20 s ends first, then the others play. The engine simulates one tick *before* that wait; a rule built on "the first tick" once switched the wait off for everybody.
- **Scripts that wait for a second player.** `(players)` lists only those with a body, so two who are left still satisfy them; only somebody who is alone was stuck, in two places. `dropout.cpp` helps there, and only while everybody but one player is gone:
  - The Silent Cartographer ends once both front seats of the Pelican are taken (`vehicle_test_seat_list`, `0xB06C2C`). For the last player either seat counts as both.
  - Cursed Halo's last level (`zuh`, script `main_wave`) starts the next wave while `(player0)` and `(player1)` are alive. `(player1)` is nobody then, which the engine reports as health -1 (`0xC58700`); on that map it now counts as alive. Nothing else on that map asks for health.
  `game_is_cooperative` stays true: the script may already stand in the wait when the other one drops out, and scripts that only run alone (the special moves) could start.
- **Not covered:** the host dropping out ends the mission for all (nobody else has the ticks); leaving through the pause menu still ends it for all, as in the stock game; a machine whose own game has ended can't rejoin.

## Missions with 3 to 16 players (`src/mcc/module/entry/halo1/regroup.cpp`)
Applies to 3-4 players in split-screen, up to 16 online, and mixed. With two players every hook passes straight through.

**Why it's needed (read from all ten map files, measured on the bench):**
- The scripts teleport, seat and freeze only `(list_get (players) 0)` and `1`. The list (`0xC56F98`) holds the players with a body, last player record first, so with three players the host's first player is left out. Without the fix: Assault on the
  Control Room left them in the hidden cutscene room, and respawns brought the others there too; 343 Guilty Spark left one player in the dropship.
- Every mission has two starting places (scenario `+0x354`), so player 3 had no body until someone walked off one.

**What the mod does.** `(players)` 1 is the anchor, everybody after it an extra. All decisions come from simulation state and nothing is remembered between ticks, so all machines agree and checkpoints need no handling.
- **Teleport** (`0xC57B9C`, script function `0xB196D0`): when a script moves the anchor, the extras get the same call. The engine's own placement (`0xAD2FBC` -> `0xAD2920` -> `0xBB019C`) keeps bodies out of walls and out of each other. The mod then checks that the
  spot is in sight of the anchor, on ground that is not a vehicle or somebody's head, at least 0.5 from everybody else, and in no trigger volume the anchor isn't in; otherwise it looks for a better one 0.7 to 2.8 units around the anchor, then around the teammates within 8 units of it. `volume_teleport_players_not_inside` (`0xC57200`) moves everybody by itself.
- **Seats** (`0xB062C4`, `0xB067AC`): extras get a seat in the anchor's pelican. A player's model has sitting animations for the two front seats only, looked up by seat name while sitting down, so for that call a back seat carries the front one's name.
- **Second dropship:** a pelican has 10 rider seats. An extra who finds none gets one in a second pelican, which the mod makes and attaches to the first (`objects_attach`, `0xB3BFB0`), 9 units behind and 3 above it; `0xB359E8` on an attached object sets a position relative to its parent. It follows exactly, is deleted with the first, and players can't climb in by themselves (`+468`, 0x2000). Nothing remembers it: it's the pelican whose parent (`+216`) is a pelican with the same tag. All its seats count as back seats. It ignores terrain, so it can stand in trees.
- **Crash in the back seats, fixed:** no weapon counts as usable there, for want of an animation. When the one in hand is empty, as Cursed Halo's fists always are, the HUD of each PC's first player looks for one to swap to, finds none, and reads the state of weapon -1 (`0xB7693C`). The mod returns an empty state for it.
- **Getting out, how the game does it** (`0xB07C84`, behind `unit_exit_vehicle`, `vehicle_unload` and the button): it plays the seat's "exit" animation (state byte `+643` = 27) while the body stays attached, and lets it go at the last frame where the animation has carried it. The marines have one for every seat, players only for the front two; with that one a player in the back would step out inside the pelican.
- **Getting out from the back:** a marine's skeleton is a player's plus one bone (index 16 of 20). `decode_animation` (`0xC41984`) leaves that bone out when a player plays a marine's animation: rotations from the marine, bone lengths from the player, the path from the marine. So everybody sits on the bench in the marines' pose (before, they stood in the air) and climbs out of their own seat, 5 ticks apart, front to back, once those in front are on their way. Whoever sits in the added pelican then takes a front seat of the first for it. Everybody who doesn't touch the stick walks a few steps clear of the ramp (`Walk`, writes the stick at `+600` after the players' input). Anybody still seated when the pelican flies off (0.1 units a tick) is put beside a teammate as before.
- **Freezing** (`0xB064B0`): extras are frozen with the anchor; unfreezing one player unfreezes all.
- **Weapons:** what a script hands to the anchor (`player_add_equipment`, `0xB1DB54` -> `0xAD0174`), such as the pistols on the bridge of The Pillar of Autumn, the extras get too.
- **Cryotubes** (The Pillar of Autumn, stock and Cursed Halo): the script seats two players in the vehicles `cryotube_1` and `_2`. The room's 8 other chambers are machines with the same model and no seat. When the anchor gets into `cryotube_2`, each extra gets the nearest chamber in front of it: the mod makes a cryotube vehicle in its place, deletes the machine and seats the extra. After those 8 it uses the empty bays in the room's two long walls (22 bays, 7 of them filled by the map), at fixed coordinates that hold for both campaigns and are only used while `cryotube_2` stands where they expect it. These tubes open and close with `cryotube_2` (`0xB012A8`, 0x25 and 0x26), and the extras get out with the anchor. Without it they stood beside the tubes, in Cursed Halo posed as if holding a pistol: a new body starts in an armed pose, and getting out of a seat is what puts that right.
- **Other vehicles:** when a script seats the anchor in something that is no pelican, the extras take any free seat that doesn't steer. As a cutscene ends (`0xAC706C`), an extra on foot and more than 30 units from the two players the mission knows is put beside the anchor.
- **Tight places:** a player who spawns with both starting places taken gets a spot beside any teammate who has room; the lifeboat Halo opens in has none around the first.
- **Spawning:** with both starting places taken, or the picked one more than 10 units from every teammate, a player gets their body beside a teammate (through the chooser hooks in `hotjoin.cpp`).

Each action logs one `[RG]` line.

**Limits:** scripts that test or hurt one certain player (some explosions and kill zones) still know two. In The Silent Cartographer the two dropships land
about 7 units apart, as the script wants.

**Open issues, climbing out of the pelican:**
- With more than 10 players in one pelican, those from the added one appear in the first one's doorway and climb out from there.
- On the narrow ledge of Assault on the Control Room, with 16 players who don't touch the stick, three were still moved about 1 unit aside, 70 ticks after landing (stock map; not seen in Cursed Halo).
- Not tested: Anniversary graphics, players who steer as they land, the real internet, more than 4 machines.

### Script lists, respawns, checkpoints and waits (`src/mcc/module/entry/halo1/crowd.cpp`)
All apply from 3 players on; with two the engine's own code runs. Found by comparing with [OpenCE](https://github.com/OpenCommunityEdition/OpenCE), which allows 128 players.
- **Script lists** (`0xC56F98`): scripts share 48 lists with 128 entries, freed after each tick's scripts, and every `(players)` takes one entry per player. The Library used 96 at once with 16 players. When none is left, lists lack players without any error: after 12 `(players)` in one tick a scripted kill of player 0 hit nobody. The mod hands out the tick's last list again while it still names the same players and no script variable keeps it (the engine changes kept lists when an object dies). The Library then uses 19.
- **Respawns** (`0xAD03C0`): the engine waits until no player anywhere on the map is in danger, so one fight kept all the dead out. The mod looks at one teammate at a time: on the ground, no enemy projectile within 15 units, no enemy attacking them (the engine's own test `0xBCF01C`, with the actors' knowledge of all other players hidden for the call). It picks from the largest group (30 units), never a lone straggler, and after 10 s anybody on the ground. The choice itself is `src/mcc/online/RespawnChoice.h`, tested by `tests/respawn_choice_test.cpp`.
- **Checkpoints** (`0xAAFD48`, `game_safe_to_save`, asked every 10 ticks while a save waits and by some scripts): the engine wants every player on the map out of danger, on the ground and alive at once. From 3 players on, one safe player is enough: on the ground, no enemy projectile within 15 units, no live grenade within 8, no unit about to blow up or strike within 15, no enemy attacking or seeing them. A save can now hold dead players; after a load they respawn as usual.
- **Waiting for everybody:** `(sleep_until (volume_test_objects_all V (players)))`, also inside `and` / `or`, goes on once one player is in the volume. Tests under `not` or in an `if` ask something else ("has anybody left?") and stay as they are, and so do lists of actors. The mod reads this from the running script's stack (thread +6, frames of expression +20 and previous +34) and expressions (`0x1C421A0`).
- **Doors that close behind the group:** if the script sets a door, a device group or a device's power to 0 before it waits again, everybody outside is first put beside those inside, within the volume, also out of vehicles. If somebody finds no room, the script keeps waiting and tries again. In the stock campaign and Cursed Halo these are three: `tunnel_trigger_close` (The Pillar of Autumn), `enc6_4_trigger` (The Library) and `cinematic_bridge` (The Maw). Other waits, such as those that set enemies moving, bring nobody.

### Hazards (`src/mcc/module/entry/halo1/hazards.cpp`)
Scripts hurt players one by one: `(if (volume_test_objects V (player1)) (damage_object E (player1)))`. In all of Cursed Halo's and the stock maps, testing player 2 (the anchor) alone against a volume always means a hazard.
- **Volume test of the anchor alone** (`0xC572B0`, `0xB721CC` from the script function `0xB19384`): true when the anchor or an extra is inside; who was is remembered for this tick. `water` and `lava` are left to `regroup.cpp`.
- **`damage_object` on the anchor** (`0xC58310`): hurts those who were inside; without such a test in the same tick (the generators) the anchor and all extras.
- **`object_set_scale`** (`0xB3BF34`) and **`unit_set_maximum_vitality`** (`0xC58478`) on the anchor reach the extras, and scaling `kart14` the added karts.
- The bench's `hs` line runs outside the tick: things dropped by somebody it kills with `damage_object` lie up to 0.0004 apart on host and clients, also without this code. Not so when the map's own script does it.

## Workshop campaigns need Halo CE multiplayer installed
For any map whose name starts with `ugc://` the Anniversary engine loads the multiplayer map `beavercreek` as a stand-in (`0x4143E0`, read). `halo1\maps\beavercreek.map` is only in Steam's multiplayer package (DLC 1080080, depot 976734); the campaign package (1064221) lacks it. Without it the loader thread (`0x4D7D20`) tries to read a file that isn't open, forever, and the PC stays on the loading screen (first internet test, 2026-12-27, client's dump). The mod asks for it before the launch (`src/mcc/online/WorkshopContent.cpp`).

**The check** uses what MCC has (addresses in the MCC exe). It runs before the two ways to start a campaign: the mission screen (`0x50E914`) and Resume or a new campaign (`0x4B21E8`), only for Workshop maps whose game is Halo CE (`0x209C4BC` finds the map by its GUID):
- Every squad member tells the others what is installed, without the mod: one bit per game and mode, `2 * game + (1 for multiplayer)`, at +16 of the member's record (`0x256520` fills it from Steam's DLC state). Measured on the bench: with 1080080 and depot 976734 taken out of one copy, the host sees 0x15 instead of 0x17 for it (`scratch/bench/content.py`).
- `0x251354` (party, ui, list of map ids) checks all members against a list and shows MCC's own dialog `$DLG_PEER_CONTENT_NOT_INSTALLED`, then refuses to start. `0x4B21E8` (campaign launch, already hooked in `ResumeMenu.cpp`) calls it, but for a Workshop campaign MCC's own list holds only -1, which asks for the Workshop item alone. The mod calls it first with the id of a Halo CE multiplayer map (10 to 28 in the content table), which stands for the whole package.
- `0x3C40C4(0, 1)` checks this PC itself and offers to install what is missing.
- Only the host needs the mod for this. Log: `[WC]`. Not covered: custom games on Workshop maps, damaged files.
- The bits say what Steam has installed, not whether the files are intact.

## Workshop campaigns: Cursed Halo Again (2962107814)
- **The reverse pistol** (`src/mcc/module/entry/halo1/reversepistol.cpp`, also in split-screen and alone): the maps' `reverse_pistol_update` sets and saves player 1's look setting on every machine (`0xAE5B20`). The mod drops the call when it comes from that script (thread `+2`, `+4`), looks each tick
  which local players have `weapons\reverse\reverse` in hand, and flips the byte the game reads for their input (`0x2EA0610 + 0x8A0 * input + 0x896`), right after the game has written it fresh for the frame (`0xBFA40`). Nothing is saved, nothing has to be put back.
Every machine needs the same version of the mod. Its maps are ordinary Halo CE maps, so all of the above applies. Read from its 17 maps, and measured:
- Each map has about 110 more scripts than the stock one. The special moves switch themselves off in co-op, and the Twitch effects only run when an outside program sets a number in the game's memory; on one machine only, that would break the co-op.
- No script takes anything from the PC it runs on into the simulation. `sound_impulse_time` uses durations stored in the map (all 1833 in one map compared), not the language or sound settings. The first mission's tutorial waits for a button on the local PC, but co-op skips it.
- **Kart races** (c30, c31, c33-c36, between The Library and Two Betrayals): the maps give two players one kart with two seats (`kart14`). The mod adds a kart for every two players after those (one with 3-4 players, three with 7-8) beside or behind it, on level ground with nothing in between, when the script seats the
  players; if the grid is full, around the karts it added before. The first of each two drives, the other rides along. These karts have no scenario name, which is how they are found again, so checkpoints need no handling. An empty one serves two players on foot within 15 units; if nobody is, it comes to players on foot who have none, for who respawns or drove it into the water.
  Water and lava kill everybody, every time (the scripts: two players, once each).
- **Laps and results in those races** (`src/mcc/module/entry/halo1/race.cpp`, from 3 players): the scripts count checkpoints for `kart14` only (`arp14`; volumes `$const_checkpoint00` to `04`). The mod counts them for every player kart, each on its own, and answers the script's test of
  `kart14` with "is the furthest player kart ahead of `arp14`?". So the best player kart gives the lap, the place and the end of the race, a lapped or parked kart adds nothing, and the closing camera (`0xBE3F28`) shows the kart that finished. A kart that is new, or was brought to somebody on foot, takes over the progress of the
  nearest kart with a player in it. The counts are in the values of the last 8 of the 1024 `hs globals` records (`0x1C403A8`; 467 of the game's come first, then the map's, about 555 in all): part of the game state, so checkpoints, Resume and repairs carry them.

- **Item boxes and the blue shell in those races** (`race.cpp`, from 3 players): the script asks whether `kart14` is in `triggerNN` and then hands out in one go: a weapon and grenades to the passenger, a shield and health to player 0 and player 1. The mod answers for every kart with a player in it; until the script's next volume test, in the same
  tick and script thread (`0x1C403B0`, thread at `+8`), `(list_get (players) 0/1)` (`0xC57E54`) is that kart's driver and passenger and `vehicle_test_seat` (`0xB06D80`) asks that kart. A driver alone gets no weapon, as the script only arms passengers. The shell is attached (`0xB3BFB0`) to the leading player kart (a tie: the one nearest to its
  next checkpoint), and its explosion (`0xC581AC`) goes where the shell hangs, so nothing has to be saved. The lightning shrinks everybody; its flash (effect `kart\scenery\zap\effects\zap`, the same function) is made on every player kart.

## Halo 2 (read; one failed run)

- `synchronous-update` carries 16 players and 17 machines, `synchronous-actions` 4 players per machine, so three machines should fit.
- With 3 machines the mission starts, both clients stay on "Starting game...", and the session drops after about 40 s. With 2 machines the same steps work.
- Suspects: when the host prepares a campaign (`0x893950`) it sets max players 2 (`0x893CA4`) and max peers 1 (`0x893CB1`); the launcher (`0x39A00`, state 9) waits for a number of joined machines. Check first
  whether the third machine simply misses the start message, as in Halo CE.

## Dead ends

- **Explanations for the missing fourth machine that were wrong:** the mod's hold at the start (shortened to 3 s: no change), and packets over MCC's 1196 bytes (biggest seen 805).

- **Getting a third machine through Halo CE's own lobby admission** (30 test builds in September). Even a perfect 3-machine lobby has no way to carry the third machine's ticks, and forcing the host to wait for it
  stopped everyone from playing in all 10 logged runs.
- **Dropping ticks that arrive early.** On a jittery link with a 300 ms round trip the late machine then never caught up.
