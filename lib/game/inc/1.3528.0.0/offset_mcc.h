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
DefOffset(OFFSET_MCC_PF_UI_DRAW, 0x65C220) // menus and loading screens (Scaleform): draws a frame, on the UI thread; mcc/MenuRenderLock.cpp has these nine
DefOffset(OFFSET_MCC_PF_UI_SUBMIT, 0x890E08) // hands that frame to the graphics card, on a render thread
DefOffset(OFFSET_MCC_PF_UI_SETUP, 0x890848) // prepares for the first frame, on a render thread
DefOffset(OFFSET_MCC_PF_UI_SPRITE, 0x8EE9E0) // void(self, sprite sheet*, float x, float y, pixels*, float width, float height): changes a part of it
DefOffset(OFFSET_MCC_PF_UI_TEXTURE_ADD, 0x660D88) // its texture manager: takes a new texture and fills it
DefOffset(OFFSET_MCC_PF_UI_TEXTURE_ADD_DEPTH, 0x660F40) // same for a depth texture
DefOffset(OFFSET_MCC_PF_UI_TEXTURE_SERVICE, 0x660B50) // same: works off the waiting textures
DefOffset(OFFSET_MCC_PF_UI_TEXTURE_INIT, 0x6FDE60) // creates one texture
DefOffset(OFFSET_MCC_PF_UI_TEXTURE_UPLOAD, 0x661504) // fills one texture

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
