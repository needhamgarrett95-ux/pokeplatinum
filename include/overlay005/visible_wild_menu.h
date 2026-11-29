#ifndef POKEPLATINUM_VISIBLE_WILD_MENU_H
#define POKEPLATINUM_VISIBLE_WILD_MENU_H

#include "battle/battle_system.h"
#include "bg_window.h"

typedef struct VisibleWildMenu VisibleWildMenu;

// Result of one VisibleWildMenu_Update call. The driver owns the injection:
// it reads the chosen move (FIGHT) or sets resultMask (RUN) itself, so the
// menu is a pure input device and never touches battlerActions.
typedef enum {
    VISIBLE_WILD_MENU_WAITING = 0, // no choice yet; keep pumping the menu
    VISIBLE_WILD_MENU_FIGHT, // player picked a move; chosen slot/move are valid
    VISIBLE_WILD_MENU_STRUGGLE, // all 4 moves have 0 PP; driver injects Struggle
    VISIBLE_WILD_MENU_RUN, // player picked RUN; driver sets resultMask = 0x85
    VISIBLE_WILD_MENU_ITEM, // player picked a Ball; chosen ball item is valid
} VisibleWildMenuResult;

// Create the on-map fight menu for a headless visible-wild battle.
// battleSys is the headless BattleSystem; its battleMons must already be
// populated (call after BattleSystem_InitPartyOrder, as the HUD is).
// bgConfig is the field's BgConfig (fieldSystem->bgConfig); the menu draws
// on BG_LAYER_SUB_0, the bottom (touch) screen. The Poketch is already shut
// down by the time this runs (State 1 polled IsBottomScreenDone), so the
// sub screen is free. All menu allocations come from HEAP_ID_BATTLE.
VisibleWildMenu *VisibleWildMenu_New(BattleSystem *battleSys, BgConfig *bgConfig);

// Pump once per frame while battleCtx->command ==
// BATTLE_CONTROL_COMMAND_SELECTION_INPUT. Reads touch first, falls back to
// the D-pad, and returns the player's choice (or WAITING). The battle VM
// is NOT pumped while this returns WAITING; the driver holds the battle
// paused at COMMAND_SELECTION_INPUT until a choice is made.
VisibleWildMenuResult VisibleWildMenu_Update(VisibleWildMenu *menu);

// Chosen move slot (0-3) and move ID. Valid only when the last Update
// returned VISIBLE_WILD_MENU_FIGHT.
int VisibleWildMenu_GetChosenMoveSlot(VisibleWildMenu *menu);
u16 VisibleWildMenu_GetChosenMove(VisibleWildMenu *menu);

// Chosen Ball item ID. Valid only when the last Update returned
// VISIBLE_WILD_MENU_ITEM (Phase D Ball Picker).
u16 VisibleWildMenu_GetChosenBallItem(VisibleWildMenu *menu);

// Destroy the menu. Strict teardown order (before Heap_Destroy and
// Overlay_UnloadByID in VisibleWildBattle_Teardown):
//   1. Window_Remove every button window (frees the pixel buffers).
//   2. Bg_ClearTilemap on BG_LAYER_SUB_0.
//   3. Bg_FreeTilemapBuffer on BG_LAYER_SUB_0.
// State 3's FieldSystem_InitBottomScreen re-initializes SUB_0 from scratch,
// so the sub screen is clean for the Poketch reload.
void VisibleWildMenu_Delete(VisibleWildMenu *menu);

#endif // POKEPLATINUM_VISIBLE_WILD_MENU_H
