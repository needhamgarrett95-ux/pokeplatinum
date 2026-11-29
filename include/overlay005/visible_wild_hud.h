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

#endif // POKEPLATINUM_VISIBLE_WILD_HUD_H
