#ifndef POKEPLATINUM_VISIBLE_WILD_HUD_H
#define POKEPLATINUM_VISIBLE_WILD_HUD_H

#include "battle/battle_system.h"

typedef struct VisibleWildHud VisibleWildHud;

// Create the on-map HP bar HUD for a headless visible-wild battle.
// battleSys is the headless BattleSystem; its battleMons must already be
// populated (call after BattleSystem_InitPartyOrder). The HUD owns two
// healthbox sprites on the field's main OAM, a dedicated SpriteList, and a
// FontSpecialChars context for the level/HP digits. All HUD allocations
// come from HEAP_ID_BATTLE.
VisibleWildHud *VisibleWildHud_New(BattleSystem *battleSys);

// Pump once per frame inside FieldTask_VisibleWildBattle. Pumps
// SpriteList_Update and polls battleMons[0]/[1].curHP; whenever a battler's
// curHP changes, the HP bar animates (via the replicated UpdateGauge) and
// the HP bar + HP digits are redrawn. This is the ONLY redraw trigger;
// the HUD never triggers off an IO opcode.
void VisibleWildHud_Update(VisibleWildHud *hud);

// Destroy the HUD. Strict teardown order (before Heap_Destroy and
// Overlay_UnloadByID in VisibleWildBattle_Teardown):
//   1. Sprite_Delete both HUD sprites.
//   2. SpriteList_Delete + ResetChar/PlttTransferList (SpriteResourceManager_Cleanup).
//   3. Free the special-chars context and the HUD struct (HEAP_ID_BATTLE).
// renderMode = 2 keeps BattlerData_Delete from touching sprites, so there
// is no double-free: the HUD sprites are driver-owned, not registered
// with BattlerData.
void VisibleWildHud_Delete(VisibleWildHud *hud);

// Phase D: on-map Poke Ball sprite for the catch throw. The ball is a
// 16x16 2D OBJ on the HUD's SpriteList (the same list as the
// healthboxes), loaded from NARC_INDEX_BATTLE__GRAPHIC__PL_BATT_OBJ
// using the ball graphics for the thrown ball item (the replicated
// sBallThrowGraphics table, indexed by ballItem - ITEM_MASTER_BALL).
// The ball sprite is created hidden; the driver shows it and moves it
// along the throw arc. LoadBall/UnloadBall are the driver's throw and
// catch-resolve hooks; the loaded tile/palette/cell/anim resources stay
// in the SpriteResourceManager until VisibleWildHud_Delete (Cleanup
// frees them), so a second throw of the same ball type reuses them.
// At most 4 distinct ball types are loaded per battle (the manager
// capacities); a 5th type reuses the first loaded ball's graphics
// instead of asserting. All functions are no-ops on a NULL hud or when
// no ball sprite exists (SetBallPos / ShowBall / HideBall).
void VisibleWildHud_LoadBall(VisibleWildHud *hud, u16 ballItem);
void VisibleWildHud_SetBallPos(VisibleWildHud *hud, int x, int y);
void VisibleWildHud_ShowBall(VisibleWildHud *hud);
void VisibleWildHud_HideBall(VisibleWildHud *hud);
void VisibleWildHud_UnloadBall(VisibleWildHud *hud);

#endif // POKEPLATINUM_VISIBLE_WILD_HUD_H
