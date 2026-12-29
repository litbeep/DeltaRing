#pragma once

#include "Offset.h"
DefOffset(OFFSET_MCC_PF_MODULELOAD, 0x1E423C) /*0x442394*/
DefOffset(OFFSET_MCC_PF_MODULEUNLOAD, 0x1E45A0) /*0x4426F8*/
DefOffset(OFFSET_MCC_PF_DELTA_TIME, 0x5A16AC) /*0x59ECEC*/
DefOffset(OFFSET_MCC_PF_GET_PROFILE, 0x38CF54) /*0x2D3094*/
DefOffset(OFFSET_MCC_PV_WINDOWFOCUSED, 0x3CAF8D8) /*0x3CAB860*/
DefOffset(OFFSET_MCC_PF_GET_INDEX_BY_XUID, 0x38A09C) /*0x2D01DC*/ // (void*, xuid) - a player's index (mcc/splitscreen)
DefOffset(OFFSET_MCC_PV_GAME_ENGINE, 0x4000BA0) /*0x3FFCAA8*/ // CGameEngine*
DefOffset(OFFSET_MCC_PV_GAME_MANAGER, 0x3F7B190) /*0x3F76E50*/ // CGameManager, the host's static instance
DefOffset(OFFSET_MCC_PV_DEVICE_MANAGER, 0x4001B78) /*0x3FFFFF8*/ // CDeviceManager*
DefOffset(OFFSET_MCC_PV_IS_IN_GAME, 0x4000B9F) /*0x3FFCAA7*/ // bool
DefOffset(OFFSET_MCC_PV_GAME_GLOBAL, 0x4000BC8) /*0x3FFCAC0*/ // CGameGlobal*
DefOffset(OFFSET_MCC_PV_CAMPAIGNS, 0x4000C40) // campaign database pointer
DefOffset(OFFSET_MCC_REMOTE_PLAYER_LIMIT, 0x513844) // the 2 in `cmp eax, 2` that limits a Halo 1/2 campaign group
DefOffset(OFFSET_MCC_QUICK_PLAYER_LIMIT, 0x4B27ED) // the 2 in `cmp [players], 2` for Resume and Quickstart, Halo 1 and 2
DefOffset(OFFSET_MCC_PV_PARTY, 0x4000D08) // party session*: int players in the squad at +3360
DefOffset(OFFSET_MCC_PF_RESUME_THERE, 0x4B139C) // bool (uint title, GUID* campaign) - whether the campaign's menu has a Resume entry; mcc/online/ResumeMenu.cpp has these five
DefOffset(OFFSET_MCC_PF_RESUME_PRESSED, 0x32C57C) // int64 (menu*) - Resume was chosen: uint title at +76, GUID campaign at +80
DefOffset(OFFSET_MCC_PF_RESUME_CHECK, 0x4B1930) // bool (ui*, uint title) - whether it may start; tells the player why not
DefOffset(OFFSET_MCC_PF_RESUME_BUILD, 0x4B170C) // int64 (ui*, int title, GUID* campaign) - puts the request together and launches it
DefOffset(OFFSET_MCC_PF_CAMPAIGN_LAUNCH, 0x4B21E8) // int64 (ui*, request*) - see ResumeMenu.cpp
DefOffset(OFFSET_MCC_PV_ROSTER, 0x4001488) // lobby roster*: vector<row*> at +8, its change event at +248; mcc/online/GuestRows.cpp has these fifteen
DefOffset(OFFSET_MCC_PV_ROSTER_SOURCE, 0x327EE48) // function table: [1] = vector<row*>* (this) - the rows the roster on screen is made from
DefOffset(OFFSET_MCC_PF_ROSTER_CHANGED, 0x2669D4) // int64 (event*) - tells the screen to make its rows again
DefOffset(OFFSET_MCC_PF_ROSTER_ICONS, 0xAF0974) // int64 (roster view*, bool show) - the rows' keyboard and controller icons
DefOffset(OFFSET_MCC_PF_PARTY_UPDATE, 0x246070) // void (party session*) - once a frame on the game thread
DefOffset(OFFSET_MCC_PV_SQUAD_IDS, 0x286A4D0) // import: network ids of the squad's PCs (halonetworklayer 109)
DefOffset(OFFSET_MCC_PF_PARTY_NOTIFY, 0x24E4B0) // void (party session*) - tells the menus that the squad's members changed
DefOffset(OFFSET_MCC_PF_LOBBY_MEMBERS, 0x24871C) // int64 (party session*, vector<member>*) - adds the members, 80 bytes each: uint64 xuid, wstring name, ...
DefOffset(OFFSET_MCC_PF_LOBBY_ADD, 0x2663F4) // int64 (vector<member>*, member*) - adds a copy
DefOffset(OFFSET_MCC_PF_LOBBY_FILL, 0x4E417C) // void (screen*, bool all) - the rows of the waiting lobby; right after it the check whether they are out of date
DefOffset(OFFSET_MCC_PF_LOBBY_ORDER, 0x30C12C) // uint (row**, row**) - 1 when the first goes before the second: uint64 xuid at +720
DefOffset(OFFSET_MCC_PF_LOBBY_PRESS, 0x4E707C) // bool (screen*, int action) - a button; its two lists of rows are at +2288 and +4032
DefOffset(OFFSET_MCC_PF_LOBBY_ROW, 0x4A33AC) // row* (list item*) - or 0 when it's another kind
DefOffset(OFFSET_MCC_PF_MESSAGE, 0x36F680) // uint (0, char* title, char* body, bool) - a message box with OK
DefOffset(OFFSET_MCC_PF_MEMBER_INDEX, 0x3A1040) // int64 (this, uint64 xuid) - the member's PC, or -1
DefOffset(OFFSET_MCC_PF_CAMPAIGN_START, 0x50E914) // int64 (screen*) - the mission screen's start: campaign* at +9328, uint16 mission at +9340; mcc/online/WorkshopContent.cpp has these five
DefOffset(OFFSET_MCC_PF_SQUAD_HAS_CONTENT, 0x251354) // bool (party session*, ui*, vector<int>* content ids) - tells the player when somebody in the squad lacks one
DefOffset(OFFSET_MCC_PF_HAS_CONTENT, 0x3C40C4) // bool (int game, int 0 campaign, 1 multiplayer) - this PC; offers to install what is missing
DefOffset(OFFSET_MCC_PF_FIND_MAP, 0x209C4BC) // map* (maps*, GUID*) - 0 when unknown; the map's second virtual function is its game, 0 = Halo CE
DefOffset(OFFSET_MCC_PV_LIBRARY, 0x3F66780) // object*: at +32 an object with maps* at +136
DefOffset(OFFSET_MCC_PF_UI_DRAW, 0x65C220) // menus and loading screens (Scaleform): draws a frame, on the UI thread; mcc/MenuRenderLock.cpp has these nine
DefOffset(OFFSET_MCC_PF_UI_SUBMIT, 0x890E08) // hands that frame to the graphics card, on a render thread
DefOffset(OFFSET_MCC_PF_UI_SETUP, 0x890848) // prepares for the first frame, on a render thread
DefOffset(OFFSET_MCC_PF_UI_SPRITE, 0x8EE9E0) // void(self, sprite sheet*, float x, float y, pixels*, float width, float height): changes a part of it
DefOffset(OFFSET_MCC_PF_UI_TEXTURE_ADD, 0x660D88) // its texture manager: takes a new texture and fills it
DefOffset(OFFSET_MCC_PF_UI_TEXTURE_ADD_DEPTH, 0x660F40) // same for a depth texture
DefOffset(OFFSET_MCC_PF_UI_TEXTURE_SERVICE, 0x660B50) // same: works off the waiting textures
DefOffset(OFFSET_MCC_PF_UI_TEXTURE_INIT, 0x6FDE60) // creates one texture
DefOffset(OFFSET_MCC_PF_UI_TEXTURE_UPLOAD, 0x661504) // fills one texture
DefOffset(OFFSET_MCC_PF_WEBSOCKET_CLOSE, 0x2673590) // libHttpClient shutdown callback, plain; mcc/WebsocketRace.cpp has these two
DefOffset(OFFSET_MCC_PF_WEBSOCKET_CLOSE_TLS, 0x2673860) // same, TLS (rta.xboxlive.com uses wss)

DefOffset(OFFSET_MCC_WS_PF_MODULELOAD, 0x1DFD5C) /*0x42F168*/
DefOffset(OFFSET_MCC_WS_PF_MODULEUNLOAD, 0x1E00C0) /*0x42F4CC*/
DefOffset(OFFSET_MCC_WS_PF_DELTA_TIME, 0x585CBC) /*0x5829AC*/
DefOffset(OFFSET_MCC_WS_PF_GET_PROFILE, 0x376F58) /*0x1E04E4*/
DefOffset(OFFSET_MCC_WS_PF_GET_INDEX_BY_XUID, 0x374164) /*0x2BD620*/
DefOffset(OFFSET_MCC_WS_PV_GAME_ENGINE, 0x3E4F9F8) /*0x3E4B048*/
DefOffset(OFFSET_MCC_WS_PV_GAME_MANAGER, 0x3DCA200) /*0x3DC54D0*/
DefOffset(OFFSET_MCC_WS_PV_DEVICE_MANAGER, 0x3E509C0) /*0x3E4E590*/
DefOffset(OFFSET_MCC_WS_PV_IS_IN_GAME, 0x3E4F9F7) /*0x3E4B047*/
DefOffset(OFFSET_MCC_WS_PV_GAME_GLOBAL, 0x3E4FA18) /*0x3E4B060*/
