# Online campaign co-op with more than 2 players

Addresses are for MCC 1.3528.0.0. "Read" means read in the shipping binary, "measured" means seen on the [test bench](TEST_BENCH.md) or in logs.
Names of Halo 1 functions come from the symbols of the 2011 Xbox 360 Anniversary build.

**State:** in Halo CE three machines play one mission together, without any setting: they start at the same moment, all three controllers work, all three simulate the same world, and they leave together. Halo 2 is not working with 3 yet.
Everything was tested on one PC with hidden copies, never over the internet.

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
  at `+240`, player count at `+752`. Every machine gets the same list, about 2 s before `0x67AB0` runs (measured).
- The host's flow control: `0x55F60` sets the byte `0x2E3B468` once per frame, and with 0 the next `0x56770` lets no tick run.
- Leaving: the byte `0x2E3B824` starts the normal exit. The pause menu sets it, and on the partner the script does (`0x67AA0`) when the event `h1a2_coop_i_wanna_quit` arrives.
- `0x2EA74F8` is the simulation's random seed. If two machines have the same seed at the same tick, their worlds match.

## What the mod does

`src/mcc/online/TickLink.h` is the protocol: unreliable packets on MCC network channel 1102, the client confirms the next tick it needs and sends its input along, the host repeats what is unconfirmed. No engine code, tested by
`tests/tick_link_test.cpp`. `src/mcc/module/entry/halo1/online.cpp` is the engine side, `src/mcc/online/Online.cpp` holds the setting and the lobby limits.

- **Lobby:** the campaign's player limits (database behind `0x4000C40`) and the group check at MCC `0x513844` go from 2 to 4.
- **Player count and owner:** after setup and before the players are created, the count is raised and each machine owns the player with its client number.
  The count is the number of machines in MCC's launch options, one player each. With 2 or fewer, outside the campaign and offline the game is left alone.
- **Input:** every client sends a list of (player number, 48-byte action) with each confirmation. A sequence number keeps an overtaken packet from bringing back an old action. The list has one entry
  per machine today; it is a list so that split-screen players can be added.
- **Host:** puts each action into the slot of its player number after `0xAB1324`, records every tick with the slots of players 2 and 3 attached, and sends it to each client. All ticks are kept (22 MB per hour), so a machine
  can join late.
- **Clients (all of them):** get ticks fed into the engine's own queue before `0x56770`, at most 30 per frame. The queue's records have no room for players 2 and 3, so their actions wait in a list by tick index until `0x57100` takes that
  tick. The host's own tick messages hold two players only and are dropped (`0x554B0`, message id at `0x1B7AA68`).
- **`0x56420`** keeps running on client 1, because the host's flow control and its wait at the start depend on it. Clients 2 and up skip it: `1 - 2` is not a valid peer.
- **Start:** a third machine finishes matchmaking about 4 s after the host has started and misses the script event `Request_StartGame`. The mod fires it there (`0x5DAE0` gives the id, `0x189120` fires it).
  Each client reports when its mission has loaded. Until all have, the host takes the engine's client-ready byte back every frame, so the engine's own wait (at most 20 s) covers every machine. Only at the first start of a load:
  after a restart or checkpoint a slower machine catches up instead.
- **Falling behind:** a client that had caught up and is then 64 ticks behind pauses the host, as the engine does for client 1. The host gives up on one that makes no progress for 10 s.
- **Leaving:** while the host leaves it repeats that to every client, and they set their own exit byte. The engine's event is sent once and sometimes missed one of two clients, which then stayed for about 15 s.
- **Drift check:** each tick carries the host's random seed. The first difference is logged as `[CT] DESYNC` with the tick.

Simulated, 40 s late join: caught up in 1 to 5 s with up to 5 % packet loss and 40 to 300 ms round trip, then 7 to 33 kB/s per machine.

MCC's `network_send` is the unreliable call (at most 1196 bytes), `network_send_direct` the reliable one (at most 15360). The last argument of all three calls is a channel number; the engine uses 1002 and 1009, MCC 103.
Packets on a channel nobody reads pile up in memory, so the mod only sends to machines that spoke first.

## What the missions do with a third player (measured)

- **Scripts move two players.** They address `(list_get (players) 0)` and `1`. The list (`0xC56F98`) seems to come out in reverse order, so with three players the host is left out: in The Library it stays in the cutscene
  room. `src/mcc/module/entry/halo1/hotjoin.cpp` already knows how to put a player beside a teammate.
- **Two starting places per mission.** In "Halo" player 3 gets a body when someone steps off one of them. In "The Truth and Reconciliation" it started outside the dropship.
- **Losing any machine ends the mission for all** after about 14 s, as stock co-op does when the partner is lost. The handler is `0x55C40`.

## Halo 2 (read; one failed run)

- `synchronous-update` carries 16 players and 17 machines, `synchronous-actions` 4 players per machine, so three machines should fit.
- With 3 machines the mission starts, both clients stay on "Starting game...", and the session drops after about 40 s. With 2 machines the same steps work.
- Suspects: when the host prepares a campaign (`0x893950`) it sets max players 2 (`0x893CA4`) and max peers 1 (`0x893CB1`); the launcher (`0x39A00`, state 9) waits for a number of joined machines. Check first
  whether the third machine simply misses the start message, as in Halo CE.

## Dead ends

- **Getting a third machine through Halo CE's own lobby admission** (30 test builds in September). Even a perfect 3-machine lobby has no way to carry the third machine's ticks, and forcing the host to wait for it
  stopped everyone from playing in all 10 logged runs.
- **Dropping ticks that arrive early.** On a jittery link with a 300 ms round trip the late machine then never caught up.
