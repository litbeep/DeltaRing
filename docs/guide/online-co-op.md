# Online co-op (Halo CE)

[← Back to the README](../../README.md)

Play the Halo CE campaign online with more than two players: up to **16 players on 8 PCs**, with up to four in split-screen on each. Workshop campaigns work too; [Cursed Halo Again](#cursed-halo-again) is the one it's tested with.

> **Experimental.** Two PCs with two players each have played over the internet. Larger groups, up to 16 players on 4 PCs, have only run on a test bench on one PC.

## What everybody needs

- The Steam version of MCC, started with anti-cheat off.
- The **same version of DeltaRing**. Start the game once with a connection to update.
- For a Workshop campaign: the same version of it, and **Halo CE multiplayer installed** in MCC. Without that part the campaign can't load, so the mission doesn't start and MCC says that content is missing.

The host should have the fastest connection. Four PCs need about 2 Mbit/s of upload.

## Playing

1. On PCs with several players, set up [split-screen](split-screen.md) first. Those players show in the lobby as "Name (2)".
2. Get everybody into one MCC squad, as usual.
3. Start a Halo CE mission. There's nothing to turn on.

- **Somebody drops out:** the others play on.
- **A PC drifts out of sync:** it takes over the host's world within a few seconds.
- **Resuming:** *Resume* on the Halo CE page brings everybody back to the last checkpoint. It needs the same number of players as before.

## Cursed Halo Again

[Cursed Halo Again](https://steamcommunity.com/sharedfiles/filedetails/?id=2962107814) is made for one or two players. DeltaRing adds what a bigger group needs:

- **Races:** a kart for every two players. Laps, item boxes and the blue shell work for all of them.
- **Reverse pistol:** it flips the controls of whoever holds it, not always player 1's.
- **Scripted hazards** hurt every player, not just the first two.

The openings of all 17 missions have been tested with 3-4 PCs, but not every mission from start to finish.

![The views of all 16 players at the start line of a Halo Kart race](../images/halo-ce-16-players.jpg)

*16 players on four copies of the game, all on one test PC.*

## Limits

- Only Halo CE. Halo 2 doesn't work with three PCs yet.
- [Spawning](spawn-menus.md), [hot join](players-and-hot-join.md) and Anniversary graphics for 3-4 players on one screen are off online.
- Some explosions and kill zones in the missions still only know two players.

How it works inside: [Online campaign co-op](../ONLINE_COOP.md).
