#pragma once

#include "Offset.h"

DefOffset(OFFSET_HALO1_PF_RENDER, 0x1F05B0)
DefOffset(OFFSET_HALO1_PF_GAME_START, 0x939D0) // engine game_start(self, manager, game_options)
DefOffset(OFFSET_HALO1_PF_HS_COMPILE, 0xB21470) // compile + run a console script: (const char* text)

DefOffset(OFFSET_HALO1_PF_4PLAYERS, 0x67492)
DefOffset(OFFSET_HALO1_PF_PAUSE, 0x427978)
DefOffset(OFFSET_HALO1_PF_IDK, 0x85428) // jz: no game frame while the level is unloaded; halo1/nextmission.cpp

DefOffset(OFFSET_HALO1_PV_PLAYER_COUNT, 0x1B7B910)

// spawning (mcc/spawn; found through the retail cheat_spawn_warthog / cheat_all_chars / ai_attach_free script functions)
DefOffset(OFFSET_HALO1_PV_PLAYERS, 0x1C40480) // players data array*, element 0xC20, unit index at +0x64
DefOffset(OFFSET_HALO1_PF_TAG_ITERATOR_NEXT, 0xA9B43C) // int (tag_iterator*)
DefOffset(OFFSET_HALO1_PF_TAG_GET_NAME, 0xA9B25C) // const char* (int tag)
DefOffset(OFFSET_HALO1_PF_TAG_GET, 0xA9B648) // void* (int tag) - tag definition data
DefOffset(OFFSET_HALO1_PF_OBJECT_PLACEMENT_DATA_NEW, 0xB35EBC) // (data*, int tag, int owner_object)
DefOffset(OFFSET_HALO1_PF_OBJECT_NEW, 0xB35F80) // int (data*)
DefOffset(OFFSET_HALO1_PF_OBJECT_GET_ORIGIN, 0xB37DE0) // (int object, vector3* out)
DefOffset(OFFSET_HALO1_PF_OBJECT_TRY_AND_GET, 0xB389A4) // void* (int object, unsigned type_mask) - object data, or null
DefOffset(OFFSET_HALO1_PF_ACTOR_CUSTOMIZE_UNIT, 0xC01DD0) // (int actor_variant, int unit) - weapon, grenades, colors
DefOffset(OFFSET_HALO1_PF_AI_ATTACH_FREE, 0xBFF120) // (int unit, int actor_variant) - creates an encounterless actor

// hot join (module/entry/halo1/hotjoin.cpp)
DefOffset(OFFSET_HALO1_PF_PLAYERS_UPDATE, 0xAD0720) // void (state*) - each tick: the players' respawns (calls the below)
DefOffset(OFFSET_HALO1_PF_PLAYER_SPAWN, 0xAD4184) // void (int player) - a start location or the co-op respawn; callers check the unit
DefOffset(OFFSET_HALO1_PF_CHOOSE_START_LOCATION, 0xAD39AC) // int16 (int player) - the best free starting location, -1: none
DefOffset(OFFSET_HALO1_PF_START_LOCATION, 0xAD3940) // entry* (int16 index) - a starting location, 0x34: point, facing +0xC
DefOffset(OFFSET_HALO1_PF_OBJECT_DELETE, 0xC579D4) // void (int object) - object_destroy's; skips a player's unit
DefOffset(OFFSET_HALO1_PF_PLAYER_SET_UNIT, 0xAD2404) // void (int player, int unit) - -1 takes the player out of theirs
DefOffset(OFFSET_HALO1_PF_OBJECT_SET_POSITION, 0xB359E8) // void (int object, point3*, vector3* forward, vector3* up) - null keeps
DefOffset(OFFSET_HALO1_PF_OBJECT_TELEPORTED, 0xBA83EC) // void (int object) - what object_teleport resets after the move
DefOffset(OFFSET_HALO1_PF_PLAYER_MOVE_BESIDE, 0xAD2FBC) // bool (int player, int other, void*) - moves a just-spawned player's unit beside another player (the co-op respawn, players_update 0xAD058F); true when it did
DefOffset(OFFSET_HALO1_PV_RESPAWN_WAITING, 0x2B23718) // byte: a player has no body; players_update sets it each tick
DefOffset(OFFSET_HALO1_PV_RESPAWN_TICKS, 0x2B2373E) // int16: for how long, the co-op respawn is tried after 90

// missions with 3-4 players (module/entry/halo1/regroup.cpp); the first six are what script functions call, only they do
DefOffset(OFFSET_HALO1_PF_PLAYERS_SETUP, 0xAB0408) // int64 (int count, char* options) - gives each player an input as the map loads, in an array of 4 on the stack
DefOffset(OFFSET_HALO1_PF_SCRIPT_TELEPORT, 0xC57B9C) // void (int object, short flag, char move) - object_teleport, and object_set_facing with move 0
DefOffset(OFFSET_HALO1_PF_SCRIPT_TELEPORT_VOLUME, 0xC57200) // void (short volume, short flag) - volume_teleport_players_not_inside: every player, through the above
DefOffset(OFFSET_HALO1_PF_SCRIPT_ENTER_VEHICLE, 0xB062C4) // void (int unit, int vehicle, const char* seat) - unit_enter_vehicle; nothing when the seat is taken
DefOffset(OFFSET_HALO1_PF_SCRIPT_LOAD_VEHICLE, 0xB067AC) // short (int vehicle, const char* seats, int object_list) - vehicle_load_magic
DefOffset(OFFSET_HALO1_PF_UNIT_ANIMATE, 0xB012A8) // char (int unit, short what) - plays a unit's animation: 0x25 opens a vehicle (unit_open), 0x26 closes it
DefOffset(OFFSET_HALO1_PF_SCRIPT_EXIT_VEHICLE, 0xB06EC8) // void (int unit) - unit_exit_vehicle
DefOffset(OFFSET_HALO1_PF_UNIT_TRY_EXIT, 0xB07C84) // char (int unit, char force) - every way out of a seat with an animation: starts it, and the body is let go at its last frame; 0 when it can't
DefOffset(OFFSET_HALO1_PF_ANIMATION_DECODE, 0xC41984) // int64 (char* model, char* animation, uint16 frame, pose* out) - a pose is 32 bytes per bone: rotation, place at +16, scale at +28. The model's resting pose when the animation is for another skeleton; model 0: no such test
DefOffset(OFFSET_HALO1_PF_SCRIPT_SUSPEND, 0xB064B0) // void (int unit, char on) - unit_suspended
DefOffset(OFFSET_HALO1_PF_SCRIPT_ADD_EQUIPMENT, 0xB1DB54) // uint* (short function, unsigned thread, char, int64) - the script function player_add_equipment itself
DefOffset(OFFSET_HALO1_PF_ADD_EQUIPMENT, 0xAD0174) // char (int unit, short profile, char reset) - hands out a starting profile's weapons: the above, and each spawn
DefOffset(OFFSET_HALO1_PF_WEAPON_STATE, 0xB7693C) // void (int weapon, void* state) - age, magazines and rounds for the HUD, 32 bytes at the callers; reads object 0xFFFF for -1
DefOffset(OFFSET_HALO1_PF_CINEMATIC_STOP, 0xAC706C) // void (int64) - cinematic_stop, only scripts call it
DefOffset(OFFSET_HALO1_PF_UNIT_PLACE_AT, 0xBB019C) // char (int unit, int beside, float* point, int64, float spread, char, int64, char) - moves the unit there if a body fits and, with beside, sees it; unit -1 only tests
DefOffset(OFFSET_HALO1_PF_TRIGGER_CONTAINS, 0xB720A0) // char (short trigger_volume, float* point)
DefOffset(OFFSET_HALO1_PF_COLLISION_RAY, 0xB913FC) // char (int flags, float* from, float* vector, int ignore_object, void* result) - fraction at +0x14, object hit at +0x38
DefOffset(OFFSET_HALO1_PV_SCENARIO, 0x1C55C78) // scenario*, trigger volume count at +0x360
DefOffset(OFFSET_HALO1_PV_OBJECTS, 0x1C42248) // objects data array*, element 12: int16 salt, type at +3 (1: vehicle)
DefOffset(OFFSET_HALO1_PV_NAMED_OBJECTS, 0x2D9CDE8) // int*: the object behind each of the scenario's object names, -1: none
DefOffset(OFFSET_HALO1_PV_TAG_DATA, 0x2D9CE10) // char* - a block in a tag is at this + its address - the next
DefOffset(OFFSET_HALO1_PV_TAG_DATA_ADDRESS, 0x2EA3410) // int64
DefOffset(OFFSET_HALO1_PV_GAME_ENGINE, 0x2E9F820) // the multiplayer game engine*, null in a campaign

// Left/Right split screen (mcc/splitscreen/LeftRight)
DefOffset(OFFSET_HALO1_PF_SPLIT_GRID, 0xAC4108) // void (int views, int* columns, int* rows) - the window grid, rows first
DefOffset(OFFSET_HALO1_PF_SPLIT_WINDOW, 0xAC4154) // void (int view, int views, short rect[4], short copy[4]) - a view's window
DefOffset(OFFSET_HALO1_PF_SPLIT_DIVIDERS, 0xB32238) // void () - paints the black bands between the views
DefOffset(OFFSET_HALO1_PF_SPLIT_VIEWS, 0xB321FC) // int () - views on screen
DefOffset(OFFSET_HALO1_PV_WINDOW_BOUNDS, 0x29E05B4) // int16 top, left, bottom, right of the window being drawn
DefOffset(OFFSET_HALO1_PV_SCREEN_BOUNDS, 0x1B7D3DC) // int16 top, left, bottom, right the windows are laid out on
DefOffset(OFFSET_HALO1_SCOPE_GRID_SET, 0xAC73DC) // in the scope effects' texture transforms: the view's grid place is set
DefOffset(OFFSET_HALO1_PF_FILL_RECT, 0xAC63F4) // void (short rect[4] {top, left, bottom, right}, unsigned argb)
DefOffset(OFFSET_HALO1_PV_ANNIVERSARY_SHOWN, 0x1B7AA84) // int, nonzero while Anniversary graphics are on screen (Back switches it; 0x745B0 is bool () "Classic")

// Anniversary graphics (Saber3D) with 3-4 players (module/entry/halo1/anniversary.cpp)
DefOffset(OFFSET_HALO1_PV_LOCAL_PLAYERS, 0x2EA2D90) // players globals*, int16 local player count at +0xB4
DefOffset(OFFSET_HALO1_PV_RENDER_WINDOWS, 0x2D9CADC) // the game's view windows, 0xAC each: int16 view, rect at +0x84
DefOffset(OFFSET_HALO1_PV_RENDER_CAMERAS, 0x2D9BDD4) // the players' cameras, 0x2A8 each: field of view at +0x38
DefOffset(OFFSET_HALO1_PV_WINDOW_FIELDS_OF_VIEW, 0x1B7D6E8) // float per view, from view -1
DefOffset(OFFSET_HALO1_PF_RENDER_WINDOW_CAMERA, 0xAC450C) // void (window*, camera*) - the window's camera
DefOffset(OFFSET_HALO1_PF_SABER_HAND_OVER_VIEWS, 0x89B70) // void () - each tick: views 0 and 1 to the renderer
DefOffset(OFFSET_HALO1_PF_SABER_HAND_OVER_VIEW, 0xB29268) // void (int view) - a view's camera to the renderer's
DefOffset(OFFSET_HALO1_PV_SABER_CAMERAS, 0x2B17B90) // camera*[], int count at +8
DefOffset(OFFSET_HALO1_PF_SABER_ADD_CAMERA, 0x4684C0) // int ()
DefOffset(OFFSET_HALO1_PF_SABER_DELETE_CAMERA, 0x2B1EA0) // void (camera*)
DefOffset(OFFSET_HALO1_PF_SABER_CAMERA_SET_FOV, 0x11B020) // void (camera*, float degrees)
DefOffset(OFFSET_HALO1_PV_SABER_SPLIT, 0x2E3B821) // bool, the game's: split screen
DefOffset(OFFSET_HALO1_PF_SABER_SET_SPLIT, 0x4150F0) // void (state*) - adds or drops the second camera as the above changes
DefOffset(OFFSET_HALO1_PF_SABER_SPLIT_LAYOUT, 0x415200) // void (state*, bool split) - the cameras' viewports
DefOffset(OFFSET_HALO1_PV_SABER_SPLIT_STATE, 0x2E3CCA8) // state*, split screen at +0x41
DefOffset(OFFSET_HALO1_PV_SABER_DEVICE, 0x2E3BDD8) // device*, settings* at +0x118: pixel aspect +0x1C, width +0x20, height +0x24
DefOffset(OFFSET_HALO1_PV_SABER_CONTEXT, 0x2E3BDE0) // context*, vt+0x190 copies a region
DefOffset(OFFSET_HALO1_PV_SABER_RENDERER, 0x1C33E30) // renderer*, cameras changed at +0x92
DefOffset(OFFSET_HALO1_PV_SABER_SCENE, 0x1BEA9E0) // scene*, the frame's camera list at +0xB0
DefOffset(OFFSET_HALO1_PF_SABER_PREPARE_FRAME, 0x455170) // void (scene renderer*)
DefOffset(OFFSET_HALO1_PF_SABER_BUILD_CAMERA_LIST, 0x4547E0) // (-, list*, bool split, -)
DefOffset(OFFSET_HALO1_PF_SABER_LIST_CAMERA, 0x2EA720) // int (list*, camera*, flags, split index, 12 more) - appends a copy
DefOffset(OFFSET_HALO1_PV_SABER_ZOOMED_FOV, 0x1944B70) // float, a view below this field of view is zoomed
DefOffset(OFFSET_HALO1_PF_SABER_RENDER_FRAME, 0x455A10)
DefOffset(OFFSET_HALO1_PF_SABER_COMPOSITE, 0x45E2B0) // void (int list index) - copies the view's image to its half
DefOffset(OFFSET_HALO1_PV_SABER_VIEW_IMAGES, 0x2D62890) // texture*[2], current index at 0x1B7B11C
DefOffset(OFFSET_HALO1_PV_SABER_VIEW_IMAGE_INDEX, 0x1B7B11C)
DefOffset(OFFSET_HALO1_PV_SABER_SCREEN_IMAGE, 0x2E3D0D0) // texture*, the frame's full-screen image
DefOffset(OFFSET_HALO1_PF_SABER_TEXTURE_CREATE_CHILD, 0x1F9D20) // texture* (parent*, name, width, height, -, flags)
// void (manager*, int index) - the texture manager deletes its texture `index` (texture*[] at +0x1B8): its split
// children (+0xA8, +0xB0) first, then the texture itself; a render target set's release (0x20B000) gets here
DefOffset(OFFSET_HALO1_PF_SABER_DELETE_TEXTURE, 0x1F6BF0)
DefOffset(OFFSET_HALO1_PF_SABER_CLASSIC_HUD, 0x740B0) // void () - the classic HUD over the image: views 0 and 1, then view -1
DefOffset(OFFSET_HALO1_PF_HUD_VIEW, 0xB29438) // void (int view) - the HUD's view (window, drawing player)
DefOffset(OFFSET_HALO1_PF_HUD_VIEW_DRAW, 0xBABD38) // void (int view, state*) - the view's HUD, state 0x29E07C0
DefOffset(OFFSET_HALO1_PV_HUD_VIEW_DRAW_STATE, 0x29E07C0)
DefOffset(OFFSET_HALO1_PF_HUD_VIEW_DRAW_2, 0xB31D88) // void () - then these two
DefOffset(OFFSET_HALO1_PF_HUD_VIEW_DRAW_3, 0xAC8844) // void () - skipped while 0x2EA0218 and 0x2E3B450 are set
DefOffset(OFFSET_HALO1_PV_HUD_VIEW_DRAW_3_SKIP_1, 0x2EA0218) // int
DefOffset(OFFSET_HALO1_PV_HUD_VIEW_DRAW_3_SKIP_2, 0x2E3B450) // bool
DefOffset(OFFSET_HALO1_PF_SABER_VIEW_OVERLAY, 0x4512D0) // void (-, camera*, int split index) - a view's screen effects
DefOffset(OFFSET_HALO1_SABER_VIEW_OVERLAY_RECT, 0x4513AC) // in it, its rect is set: left r11d, top r9d, right r10d, bottom eax
DefOffset(OFFSET_HALO1_PF_SABER_SYNC, 0x89F00) // void () - each frame: the game's state to the renderer
DefOffset(OFFSET_HALO1_PF_SABER_SYNC_OBJECT, 0x7D350) // void (record*) - an object's, record {int16 index, +8 body**, +0x10 second**}
DefOffset(OFFSET_HALO1_PV_RENDER_OBJECTS, 0x29E0900) // data array*, 0x7C each: object at +0x2C
DefOffset(OFFSET_HALO1_PV_DIRECTORS, 0x2D9B960) // 0xF8 each: +0xC, update at +0x10
DefOffset(OFFSET_HALO1_PF_FIRST_PERSON_DIRECTOR, 0xC5263C) // the first-person director's update
DefOffset(OFFSET_HALO1_PF_LOCAL_PLAYER_UNIT_FLAG, 0xAB16A4) // int (int local) - the local player's unit has flag 0x1D4 & 2
DefOffset(OFFSET_HALO1_PF_FIRST_PERSON_PREPARE, 0xB27510) // void () - for the HUD's view, then
DefOffset(OFFSET_HALO1_PF_FIRST_PERSON_UPDATE, 0xB275B8) // void () - its first-person weapon, for the renderer while
DefOffset(OFFSET_HALO1_PV_FIRST_PERSON_FOR_RENDERER, 0x2EA32F8) // int
DefOffset(OFFSET_HALO1_PV_FIRST_PERSON_WEAPONS, 0x1B7AA88) // int[4] per view: the object whose nodes are at 0x1C384A0, 0xD00 per view
DefOffset(OFFSET_HALO1_PV_FIRST_PERSON_ARMS, 0x1B7AA98) // int[4], nodes at 0x1C350A0
DefOffset(OFFSET_HALO1_PF_FIRST_PERSON_SYNC, 0x7AC60) // void (int object, int slot) - a view's first-person weapon or arms (the nodes of the view it's in above) to the renderer's model for (slot, object), made on first use
DefOffset(OFFSET_HALO1_FIRST_PERSON_SYNC_SLOT_LIMIT, 0x7AE64) // in it: cmp r15d, 1 / ja - a slot past 1 gets no nodes
DefOffset(OFFSET_HALO1_PV_FIRST_PERSON_MODELS, 0x2B050E8) // the renderer's first-person models: entry*, int count at +8; entry 0x20: int slot, int object, bytes +0x1C/+0x1E hidden in view 0/1 (wanted), +0x1D/+0x1F (applied)
DefOffset(OFFSET_HALO1_PF_OBJECT_HIDDEN_VIEWS, 0xAB2890) // int (int object) - views (bits 0, 1) the object is hidden in
DefOffset(OFFSET_HALO1_PF_DIRECTOR_CAMERA_MODE, 0xB14EA4) // short (int local) - 0 in first person
DefOffset(OFFSET_HALO1_PV_HIDDEN_OBJECT_CAMERA, 0x1B87A20) // bool on, int16 mode at +2 (2 hides), int object at +0x34
// Per-player HUD (mcc/hud, module/entry/halo1/hud.cpp)
DefOffset(OFFSET_HALO1_PF_HUD_CALCULATE_POINT, 0xB56A58) // (player, placement, header, -, bool, float, short2* out, int mcc element)
DefOffset(OFFSET_HALO1_PV_HUD_VIEWPORT_BOUNDS, 0x29AF2F0) // int16 top, left, bottom, right of the view being drawn
DefOffset(OFFSET_HALO1_PV_HUD_DRAWING_PLAYER, 0x29AF2B8) // int16 local player whose HUD is being drawn

// Online co-op (module/entry/halo1/online.cpp)
DefOffset(OFFSET_HALO1_PF_TICK_APPEND, 0x58CF0) // uintptr_t (array*, record*) - appends a lockstep tick record
DefOffset(OFFSET_HALO1_PF_COOP_FRAME, 0x56770) // char (a1, a2, a3) - once per frame before the game loop: how many ticks may run
DefOffset(OFFSET_HALO1_PF_COOP_SEND_INPUT, 0x56420) // void () - sends local input to the co-op partner
DefOffset(OFFSET_HALO1_PF_COOP_TICK_POP, 0x57100) // int64_t (out*) - pops the next tick from the client queue
DefOffset(OFFSET_HALO1_PF_COOP_TICK_ACTIONS, 0xAB1324) // char (slots*, mask*) - fills one tick's player actions, before it's simulated
DefOffset(OFFSET_HALO1_PF_COOP_SETUP, 0x67AB0) // void (a1, a2, a3, a4, a5) - writes player count and owned player
DefOffset(OFFSET_HALO1_PF_COOP_CREATE_PLAYERS, 0xAC3484) // void () - allocates one player per player count
DefOffset(OFFSET_HALO1_PF_CREATE_PLAYER, 0xACF984) // int (a1, int a2, int16 local slot or -1, a4) - allocates one player
DefOffset(OFFSET_HALO1_PF_LOCAL_INPUT, 0xA997B8) // char (a1, int ticks) - once per frame: reads local slots 0-3 in order, on a client then sends each
DefOffset(OFFSET_HALO1_PF_TRANSPORT_PUMP, 0x20E3B0) // void (self) - the engine's network transport, on its main thread
DefOffset(OFFSET_HALO1_PF_LINK_STEP, 0x23B2F0) // int (link*, packet*) - every frame per connection: writes its next handshake packet if one is due (every 500 ms), gives up after 5; its size, -1: none
DefOffset(OFFSET_HALO1_PV_LINK_NUMBER, 0x2E3C13C) // int: number of the connection opened last, 0 when the DLL is loaded
DefOffset(OFFSET_HALO1_PF_TRANSPORT_UPDATE, 0x1D13F0) // int (transport*) - every 100 ms: writes the queued messages for the first machine in the list not served for 100 ms; its client number, -1: none
DefOffset(OFFSET_HALO1_PF_TRANSPORT_FLUSH, 0x1D1B90) // void (transport*) - sends what the above wrote
DefOffset(OFFSET_HALO1_PV_TRANSPORT_TARGET, 0x1B7AC4C) // int: client number being written to, -1 between packets
DefOffset(OFFSET_HALO1_PF_MATCHMAKE, 0x65F70) // void (a1, a2) - engine matchmaking worker
DefOffset(OFFSET_HALO1_PF_SCRIPT_EVENT_ID, 0x5DAE0) // int (context, name) - looks up a script event id
DefOffset(OFFSET_HALO1_PF_SCRIPT_EVENT_FIRE, 0x189120) // int64_t (context, id, args*) - fires a script event
DefOffset(OFFSET_HALO1_PF_SCRIPT_ARG_INT, 0x6F200) // void (value*, const int*) - puts an int into an event argument (two pointers, zero before)
DefOffset(OFFSET_HALO1_PV_SCRIPT_NAME_TIME, 0x2ED99E8) // the script name "time", set before the first uiConnectionTimeot
DefOffset(OFFSET_HALO1_PV_COOP_WARNED, 0x2E3C51C) // byte: "Connection lost. You will be disconnected in N seconds" is on screen; 0x3F2740 takes it off only when the other machine answers again
DefOffset(OFFSET_HALO1_PF_COOP_MESSAGE, 0x554B0) // void (self, a2, int message id, a4, a5) - receives the partner's messages
DefOffset(OFFSET_HALO1_PF_COOP_LOST_MACHINE, 0x55C40) // char () - the session's callback for every lost connection: ends the mission
DefOffset(OFFSET_HALO1_PF_COOP_PARTNER_THERE, 0x55E70) // bool () - host: the partner is connected; without it no tick is recorded
DefOffset(OFFSET_HALO1_PF_COOP_HOST_SEND, 0x55F60) // char (a1) - host, once per frame: sets the flow byte, sends the queue to the partner
DefOffset(OFFSET_HALO1_PV_COOP_CLIENT_QUEUE, 0x1BA39D8) // tick queue data*; int count at +8
DefOffset(OFFSET_HALO1_PV_COOP_HOST_QUEUE, 0x1BA39E8) // host's outgoing lockstep tick queue
DefOffset(OFFSET_HALO1_PV_COOP_TICKS, 0x1BA39F8) // int: ticks received
DefOffset(OFFSET_HALO1_PV_COOP_NEXT_TICK, 0x1B7AA70) // int: next expected tick index
DefOffset(OFFSET_HALO1_PV_COOP_SEND_SKIN, 0x1BE96F8) // byte: send skin message flag
DefOffset(OFFSET_HALO1_PV_COOP_PARTNER, 0x1BE96FC) // int: host's single tick partner client id
DefOffset(OFFSET_HALO1_PV_COOP_HOST_ID, 0x1BE9700) // uint64_t: host network id
DefOffset(OFFSET_HALO1_PV_COOP_SESSION, 0x2E3B478) // active co-op session pointer
DefOffset(OFFSET_HALO1_PV_COOP_SESSIONS, 0x2E3CE50) // session holder pointer
DefOffset(OFFSET_HALO1_PV_COOP_TICK_MESSAGE, 0x1B7AA68) // int: message id of the host's ticks
DefOffset(OFFSET_HALO1_PV_COOP_INPUT, 0x2B226F8) // uint8_t[48]: this client's own action, before it's sent
DefOffset(OFFSET_HALO1_PV_COOP_OWNED_PLAYER, 0x1B7B4AC) // int32_t: local-player selector
DefOffset(OFFSET_HALO1_PV_COOP_GAME_OPTIONS, 0x2B406C0) // MCC's launch options: int game mode at +12 (1 = campaign), int machine count at +232
DefOffset(OFFSET_HALO1_PV_COOP_READY, 0x2B2101B) // byte: host: client 1 has loaded the mission; client: this machine has
DefOffset(OFFSET_HALO1_PV_COOP_FLOW, 0x2E3B468) // byte: 0 = the host runs no ticks this frame, because client 1 is too far behind
DefOffset(OFFSET_HALO1_PV_COOP_SENT, 0x2E3B45C) // byte: the function that sets it ran in this frame
DefOffset(OFFSET_HALO1_PV_COOP_PARTNER_SKIP, 0x1BA3A38) // byte: host: client 1 pressed "skip cutscene" in its last message
DefOffset(OFFSET_HALO1_PV_COOP_SKIP_HELD, 0x2EAE0C7) // byte: client: "skip cutscene" was down when the last message was made; only a new press is sent
DefOffset(OFFSET_HALO1_PF_KEY_DOWN, 0xAD9114) // char (short key) - 72 is space
DefOffset(OFFSET_HALO1_PF_PAD_STATE, 0xAD94C0) // char* (int pad) - Y is at +29
DefOffset(OFFSET_HALO1_PV_COOP_QUIT, 0x2E3B824) // byte: leave the mission (set by the pause menu and by the partner's quit event)
DefOffset(OFFSET_HALO1_PV_COOP_QUIT_EVENT, 0x1B7AA5C) // byte: 1 = leaving through the above tells the other machines, which then leave too
DefOffset(OFFSET_HALO1_PV_SAVE_HEADER, 0x2B259D8) // char**: header of the game state every save copies; int16 player count at +292, a save is only valid while it equals the live one (0xACDDC4)
DefOffset(OFFSET_HALO1_PV_GAME_TIME, 0x2E9FD68) // game time globals*; int tick at +12
DefOffset(OFFSET_HALO1_PV_RANDOM_SEED, 0x2EA74F8) // uint32_t: simulation random seed
// Replacing a client's world with the host's (halo1/repair.cpp)
DefOffset(OFFSET_HALO1_PF_STATE_TICK, 0x56330) // char (int kind) - host: appends a tick that saves (5), loads (7), restarts (9), switches the level section (1) or goes to the next map (10); client: pops the front tick whatever it is, 0 while there is none
DefOffset(OFFSET_HALO1_PF_PENDING, 0xAC2830) // int () - between ticks: does what is asked for in the requests below, 1 when it loaded something
DefOffset(OFFSET_HALO1_PF_ANY_PENDING, 0xAC61BC) // bool () - whether anything is asked for
DefOffset(OFFSET_HALO1_PF_LOAD_STATE, 0xAC4EE8) // void () - loads the saved state; restarts the map when that isn't valid
DefOffset(OFFSET_HALO1_PF_STATE_VALID, 0xACDDC4) // char (state*) - the header fits this map and player count
DefOffset(OFFSET_HALO1_PF_CONTROL_UNIT, 0xA9AC24) // void (int local slot, int unit or -1) - the unit that local player steers; another one: aim, weapon and grenade start from it
DefOffset(OFFSET_HALO1_PF_CONTROL_BODY, 0xA9AB60) // void (int local slot, int unit or -1) - the same for the unit whose aim and buttons are read (+0x10); the engine always calls both
DefOffset(OFFSET_HALO1_PV_PLAYER_CONTROL, 0x2D8FE70) // player control globals* (596 bytes, part of the state): each local slot's aim, chosen weapon and grenade, and unit
DefOffset(OFFSET_HALO1_PV_TAGS, 0x1C34FB0) // tag table*, 32 bytes each: class +0, offset of its data +20. A sound's data: tick at which it ends when a script started it +144, its handle +148 (0xB32F00)
DefOffset(OFFSET_HALO1_PV_SEARCH_COUNT, 0x1C4216C) // int: number of the last search for objects, not part of the state; objects keep the number of the search that found them last (+72) and are skipped when it is the same
DefOffset(OFFSET_HALO1_PV_REQUESTS, 0x2B23700) // the requests: byte restart +0, load +2, saving when safe +4, save now +7, everybody dead +0x17; int16 level section +0x1E (-1 none)
DefOffset(OFFSET_HALO1_PV_GAME_WON, 0x2E9FDFC) // byte: asks for the end of the mission, as the script function game_won does; on to the next one
DefOffset(OFFSET_HALO1_PV_SAVE_HOLDER, 0x2E3B990) // object*: byte valid +32, saved state* +40 (20 bytes of text before it), int size with those +48, live state* +56, int its size +64
DefOffset(OFFSET_HALO1_PV_SAVE_THERE, 0x2B259D1) // byte: there is a saved state to load
DefOffset(OFFSET_HALO1_PV_GAME_GLOBALS, 0x2D91330) // game globals* (part of the state), this machine's id at +24
DefOffset(OFFSET_HALO1_PV_COOP_CONSUMED, 0x2E3B480) // int: ticks taken from the queue
DefOffset(OFFSET_HALO1_PV_COOP_STATE, 0x2E3B460) // int: kind of the state tick being handled or asked for, 0 none

// Reverse pistol (halo1/reversepistol.cpp)
DefOffset(OFFSET_HALO1_PF_SCRIPT_LOOK_INVERT, 0xB1FA50) // void* (short function, unsigned thread, char first, int64) - the script function player0_look_invert_pitch itself
DefOffset(OFFSET_HALO1_PF_LOOK_INVERT_SET, 0xAE5B20) // int64 (char on) - sets and saves player 0's look inversion; only that script function calls it
DefOffset(OFFSET_HALO1_PF_INPUT_PREFERENCES, 0xBFA40) // int64 (int input) - copies an input's look settings (inverted at +0x896) before each frame's input
DefOffset(OFFSET_HALO1_PV_INPUT_PREFERENCES, 0x2EA0610) // char[4][0x8A0] - each input's settings
DefOffset(OFFSET_HALO1_PF_LOCAL_PLAYER_INPUT, 0xAE6968) // int (int local) - the input a local player uses, -1: none
DefOffset(OFFSET_HALO1_PV_HS_THREADS, 0x1C35098) // hs thread data array*, records of 1300 bytes: type +2 (0: a script's), script index +4

// Script hazards for 3-4 players (halo1/hazards.cpp)
DefOffset(OFFSET_HALO1_PF_SCRIPT_TEST_VOLUME_OBJECT, 0xB19384) // ushort* (short, unsigned, char, int64) - the script function volume_test_object itself
DefOffset(OFFSET_HALO1_PF_OBJECT_IN_TRIGGER, 0xB721CC) // char (short volume, int object)
DefOffset(OFFSET_HALO1_PF_OBJECTS_IN_TRIGGER, 0xC572B0) // char (ushort volume, int list, char all) - volume_test_objects
DefOffset(OFFSET_HALO1_PF_OBJECT_LIST_FIRST, 0xBFC28C) // int (ushort list, int* iterator), -1: none
DefOffset(OFFSET_HALO1_PF_OBJECT_LIST_NEXT, 0xBFC2B8) // int (int64 unused, int* iterator), -1: none
DefOffset(OFFSET_HALO1_PF_PLAYERS_LIST, 0xC56F98) // int () - the script function (players): a new list of every player's unit, -1: no list free
DefOffset(OFFSET_HALO1_PV_OBJECT_LISTS, 0x2A06DD8) // data array*, 48 of 12 bytes: int16 salt, int16 variables that keep it +4, int16 count +6, first of 128 shared entries +8; lists nobody keeps are freed after the tick's scripts
DefOffset(OFFSET_HALO1_PF_COOP_RESPAWN, 0xAD03C0) // char () - spawns those without a body beside a teammate, if no player anywhere is in danger; tried each tick once RESPAWN_TICKS is past 90; true: everybody has one
DefOffset(OFFSET_HALO1_PV_RESPAWN_GLOBALS, 0x1C403B8) // char**: byte flags +126 (4 and 8: respawn without the danger tests), int16 why nobody respawned +130 (1 projectile or unit, 2 enemies, 3 in the air)
DefOffset(OFFSET_HALO1_PF_ENEMIES_ATTACKING, 0xBCF01C) // char (char) - some enemy is attacking or has just seen some player
DefOffset(OFFSET_HALO1_PV_PROPS, 0x2A8DA28) // data array*, 768 of 264 bytes: what one actor knows of one unit; unit +8, bit 0 of byte +259: it is a player's
DefOffset(OFFSET_HALO1_PF_SAFE_TO_SAVE, 0xAAFD48) // char () - game_safe_to_save: no player anywhere is in danger, in the air or dead; also asked every 10 ticks for a waiting checkpoint
DefOffset(OFFSET_HALO1_PV_HS_SYNTAX, 0x1C421A0) // data array*, 20 bytes each, the scripts' expressions: function +2, flags +6 (1 constant, 2 script call, 4 variable), next +8, value or first child +16
DefOffset(OFFSET_HALO1_PV_HS_FUNCTIONS, 0x18960F0) // char*[477]: the script functions, name at +8
DefOffset(OFFSET_HALO1_PF_SCRIPT_DAMAGE_OBJECT, 0xC58310) // int64 (int effect, int object)
DefOffset(OFFSET_HALO1_PF_SCRIPT_SET_SCALE, 0xB3BF34) // void (int object, float scale, short ticks)
DefOffset(OFFSET_HALO1_PF_SCRIPT_MAX_VITALITY, 0xC58478) // int64 (int unit, float health, float shield)

// Scripts waiting for a lost player (halo1/dropout.cpp)
DefOffset(OFFSET_HALO1_PF_VEHICLE_TEST_SEAT_LIST, 0xB06C2C) // char (int vehicle, const char* seat, int list)
DefOffset(OFFSET_HALO1_PF_UNIT_HEALTH, 0xC58700) // float (int unit) - -1 when unit is none

// Karts in races (halo1/race.cpp)
DefOffset(OFFSET_HALO1_PV_HS_GLOBALS, 0x1C403A8) // hs globals data array*, 8 bytes each: value at +4; the map's own come last
DefOffset(OFFSET_HALO1_PV_HS_RUNTIME, 0x1C403B0) // script runtime globals*; int at +8: the thread that runs
DefOffset(OFFSET_HALO1_PF_SCRIPT_LIST_GET, 0xC57E54) // int (int list, short index) - list_get, -1: none
DefOffset(OFFSET_HALO1_PF_SCRIPT_TEST_SEAT, 0xB06D80) // char (int vehicle, const char* seat, int unit) - vehicle_test_seat
DefOffset(OFFSET_HALO1_PF_SCRIPT_ATTACH, 0xB3BFB0) // int64 (int parent, const char* marker, int child, const char* marker) - objects_attach
DefOffset(OFFSET_HALO1_PF_SCRIPT_EFFECT_ON_MARKER, 0xC581AC) // void (int effect, int object, const char* marker) - effect_new_on_object_marker
DefOffset(OFFSET_HALO1_PF_CAMERA_SET, 0xBE3F28) // char (short point, short ticks, int object) - camera_set and camera_set_relative
