# Split-screen

[← Back to the README](../../README.md)

Up to four players on one PC, in every game of the collection.

![Four players in Halo CE](../images/halo-ce-4-players.jpg)

## Setting up players

Open the "Xbox 360" menu (`F4`, or `Start` + left stick click), add players and give each one a controller. Each player also has a controller profile, look sensitivity, team and colours there. The Advanced Menu's **Splitscreen** window (`F1`) has the same settings and more, such as armor and button bindings.

You can also use the [Players window](players-and-hot-join.md), where a controller joins by pressing A.

## Layout: stacked or side by side

Advanced Menu → **Dev Tools** → **Split-screen layout**: *Top / Bottom* or *Left / Right*. It's one saved choice for all games.

- With 2 players, each gets a full-height half. With 3, player 1 gets the left half and the others the right quarters. 1 and 4 players keep the game's own layout.
- Halo 3, ODST, Halo 4 and Reach switch at once. Halo CE and Halo 2 switch at the next mission start.

**Known limits**

- Halo CE and Halo 2 are side by side in Classic graphics only. Switching to Anniversary shows the stacked views; switching back restores side by side.
- Halo 4 on a screen wider than 16:9: each half's HUD is centred vertically but not horizontally.

## 3-4 players

- **Halo CE and Halo 2** start in Classic graphics, because their Anniversary renderers only draw two views. MCC's own graphics setting is left alone.
- **Halo 4** starts a mission with two players; the others join about 3 seconds later.

### Anniversary graphics with 3-4 players (experimental)

Advanced Menu → **Dev Tools** → *Anniversary graphics with 3-4 players*. It's off by default, is saved, and takes effect at the next mission start.

The game still draws two views per frame, so the pairs take turns and **each view updates at half the frame rate**. MCC's graphics setting decides whether a mission starts in Anniversary, and Back switches as usual.

**Known limits**

- With the option off, switching to Anniversary in a 3-4 player mission doesn't draw every view: Halo 2 is black under the HUD, and Halo CE shows two views.
- If Halo CE was already loaded in this session, the option takes effect the next time it loads.
- Side by side still starts in Classic.
- With three players, Halo 2 gives player 1 the top half; Halo CE uses quarters and leaves the fourth black.
- Halo 2's players 3 and 4 see black until they spawn, as in Classic.

## Black bars and field of view

In **Dev Tools**, on a game's own tab:

- **Remove Black Bars** (Halo 3, ODST, Halo 4, Reach and Halo 2 Anniversary multiplayer) fills the bars beside stacked views. Except in Reach, player 2's checkbox needs player 1's. Neither has an effect side by side.
- **Player 1-4 FOV** (Reach, under *Splitscreen Config Editor*) sets each player's field of view from 70 to 120, on the same scale as MCC's slider. Vehicles keep their own.
