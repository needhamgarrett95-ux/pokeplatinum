#include "overlay005/visible_wild_battle.h"
#include "overlay005/visible_wild_hud.h"
#include "overlay005/visible_wild_menu.h"

#include <nitro.h>
#include <string.h>

#include "constants/battle.h"
#include "constants/battle/battle_controller.h"
#include "constants/heap.h"
#include "constants/moves.h"

#include "struct_defs/battle_system.h"
#include "struct_defs/battler_data.h"

#include "battle/battle_context.h"
#include "battle/battle_controller.h"
#include "battle/battle_controller_player.h"
#include "battle/battle_display.h"
#include "battle/battle_io_command.h"
#include "battle/battle_lib.h"
#include "battle/battle_system.h"
#include "battle/message_defs.h"

#include "bag.h"
#include "field/field_system.h"
#include "field_battle_data_transfer.h"
#include "field_task.h"
#include "game_overlay.h"
#include "global/assert.h"
#include "heap.h"
#include "math_util.h"
#include "party.h"
#include "pokedex.h"
#include "pokemon.h"
#include "trainer_info.h"

FS_EXTERN_OVERLAY(battle);

// Per-battle working state. Allocated on HEAP_ID_FIELD2 by
// FieldTask_StartVisibleWildBattle and freed when the pump task returns
// TRUE. The battle overlay and battle heap are owned by the setup/teardown,
// not by this struct.
typedef struct VisibleWildBattle {
    FieldBattleDTO *dto;
    BattleSystem *battleSys;
    BattleContext *battleCtx;
    VisibleWildHud *hud; // on-map HP bar HUD (Phase C Step 3); NULL until setup creates it
    VisibleWildMenu *menu; // on-map fight menu (Phase C Step 4); NULL until setup creates it
    int frames;
    int lastProgressFrame; // last frame the VM made any progress
    int prevCommand; // battleCtx->command on the last progress frame
    s32 prevPlayerHP; // battleMons[PLAYER_1].curHP on the last progress frame
    s32 prevWildHP; // battleMons[ENEMY_1].curHP on the last progress frame
    int commandSelectionsSeen; // times COMMAND_SELECTION_INPUT was reached
    s32 wildStartHP; // wild curHP when the turn was injected
} VisibleWildBattle;

// Battler types for a wild single. Mirrors sSingleBattleBattlerTypes
// (src/battle/battle_main.c:948), which is static to the battle overlay
// and cannot be referenced from here.
static const u8 sVisibleWildBattleBattlerTypes[] = {
    BATTLER_TYPE_SOLO_PLAYER,
    BATTLER_TYPE_SOLO_ENEMY
};

// Empirical log for the last headless battle. Lives in overlay5 BSS so it
// survives the battle; read it with VisibleWildBattle_GetLog().
static VisibleWildBattleLog sVisibleWildBattleLog;

const VisibleWildBattleLog *VisibleWildBattle_GetLog(void)
{
    return &sVisibleWildBattleLog;
}

// Log one data[0] opcode event. Distinct values are recorded in
// first-seen order; repeats only bump the event counter. The log is the
// empirical whitelist for later steps: it lists every BATTLE_COMMAND value
// the VM actually emitted during the proof.
static void VisibleWildBattle_LogOpcode(u8 opcode)
{
    int i;

    sVisibleWildBattleLog.opcodeEvents++;

    for (i = 0; i < sVisibleWildBattleLog.opcodeCount; i++) {
        if (sVisibleWildBattleLog.opcodes[i] == opcode) {
            return;
        }
    }

    if (sVisibleWildBattleLog.opcodeCount < VISIBLE_WILD_BATTLE_OPCODE_LOG_MAX) {
        sVisibleWildBattleLog.opcodes[sVisibleWildBattleLog.opcodeCount++] = opcode;
    }
}

// Record the proof outcome in the log. Called once, just before teardown.
static void VisibleWildBattle_Finish(VisibleWildBattle *battle, BOOL turnResolved, BOOL finished)
{
    sVisibleWildBattleLog.wildEndHP = battle->battleCtx->battleMons[BATTLER_ENEMY_1].curHP;
    sVisibleWildBattleLog.wildHPDecreased = (sVisibleWildBattleLog.wildEndHP < battle->wildStartHP);
    sVisibleWildBattleLog.turnResolved = turnResolved;
    sVisibleWildBattleLog.finished = finished;
    sVisibleWildBattleLog.frames = battle->frames;
}

// First move slot with PP left. The struggling case (no move has PP) is out
// of scope for Step 1 (the lead has PP); fail loudly rather than injecting
// a bogus move.
static int VisibleWildBattle_FirstMoveSlot(BattleContext *battleCtx, int battler)
{
    int slot;

    for (slot = 0; slot < LEARNED_MOVES_MAX; slot++) {
        if (battleCtx->battleMons[battler].moves[slot] != 0
            && battleCtx->battleMons[battler].ppCur[slot] > 0) {
            return slot;
        }
    }

    GF_ASSERT(FALSE);
    return 0;
}

// Replicate BtlIOCmd_SubmitResult (src/battle/battle_io_command.c:907-949).
// It is static to the battle overlay and cannot be called from overlay5, so
// the logic is copied here verbatim. It is data-only (no display calls): it
// sums the party HP totals for each side and sets resultMask to WIN, LOSE,
// or DRAW, so BattleContext_Main forces BATTLE_CONTROL_RESULT on the next
// frame. The Frontier branch uses the resultMask carried in the message;
// wild singles never have the FRONTIER type, so the HP-total path is the
// one that runs, but the Frontier branch is replicated for exactness.
// ZeroDataBuffer (battle_io_command.c:962) only clears data[0]; the driver
// does the same at the end here.
static void VisibleWildBattle_SubmitResult(BattleSystem *battleSys, BattlerData *battlerData)
{
    ResultSubmitMessage *message = (ResultSubmitMessage *)&battlerData->data[0];
    Party *party;
    Pokemon *mon;
    int slot;
    int battler;
    int playerHP = 0;
    int enemyHP = 0;

    BattleSystem_ReceiveRecordedInputs(battleSys, message->recordedInputCount, message->recordedInputs);

    if (BattleSystem_GetBattleType(battleSys) & BATTLE_TYPE_FRONTIER) {
        BattleSystem_SetResultMask(battleSys, message->resultMask);
    } else {
        for (battler = 0; battler < BattleSystem_GetMaxBattlers(battleSys); battler++) {
            party = BattleSystem_GetParty(battleSys, battler);

            for (slot = 0; slot < Party_GetCurrentCount(party); slot++) {
                mon = Party_GetPokemonBySlotIndex(party, slot);

                if (Pokemon_GetValue(mon, MON_DATA_SPECIES, NULL) && Pokemon_GetValue(mon, MON_DATA_IS_EGG, NULL) == FALSE) {
                    if (BattleSystem_GetBattlerSide(battleSys, battler)) {
                        enemyHP += Pokemon_GetValue(mon, MON_DATA_HP, NULL);
                    } else {
                        playerHP += Pokemon_GetValue(mon, MON_DATA_HP, NULL);
                    }
                }
            }
        }

        if (playerHP == 0 && enemyHP == 0) {
            BattleSystem_SetResultMask(battleSys, BATTLE_RESULT_DRAW);
        } else if (playerHP == 0) {
            BattleSystem_SetResultMask(battleSys, BATTLE_RESULT_LOSE);
        } else {
            BattleSystem_SetResultMask(battleSys, BATTLE_RESULT_WIN);
        }
    }

    BattleController_EmitClearCommand(battleSys, battlerData->battler, message->command);
    battlerData->data[0] = BATTLE_COMMAND_NONE;
}

// Headless setup: load the battle overlay, create the battle heap, and
// replicate BattleSys_New (src/battle/battle_main.c:1013-1085) plus the wild
// singles branch (:1320-1360). BattleSys_New is static to the battle overlay
// and cannot be called from here, so the setup is a faithful copy. All
// display/UI pointers are left NULL: SetupBattleScreen and InitGraphics are
// never called in the headless flow.
static void VisibleWildBattle_Setup(VisibleWildBattle *battle, FieldBattleDTO *dto, BgConfig *bgConfig)
{
    int i, slot, gender;
    BattlerInitData battlerInitData;
    Pokemon *mon;
    BattleSystem *battleSys;

    Overlay_LoadByID(FS_OVERLAY_ID(battle), OVERLAY_LOAD_NORMAL);
    Heap_Create(HEAP_ID_APPLICATION, HEAP_ID_BATTLE, 0xB0000);

    battleSys = Heap_Alloc(HEAP_ID_BATTLE, sizeof(BattleSystem));
    MI_CpuClear8(battleSys, sizeof(BattleSystem));
    battle->battleSys = battleSys;

    // Headless: no battle display is ever initialized, so mark the render
    // mode as "no graphics" (2). This makes BattlerData_Delete skip
    // Healthbox_DestroySprites (which would dereference the NULL sprite
    // system through the zeroed healthbox) and makes the copy-back skip
    // the graphics frees. Vanilla uses renderMode 2 while the battle
    // screen is being torn down (CatchMonTask, battle_script.c).
    battleSys->renderMode = 2;

    // Headless (Phase C Step 2): mark this BattleSystem as headless so
    // BtlCmd_StartGetExpTask skips spawning BattleScript_GetExpTask, which
    // would dereference the NULL msgLoader and NULL healthbox. Only the
    // headless setup sets this; vanilla Battle_Main zeroes the struct with
    // MI_CpuClearFast before BattleSys_New, so it is FALSE (0) in every
    // vanilla battle. The data-only Exp award is Step 5; Step 2's win
    // awards no Exp.
    battleSys->headless = TRUE;

    // --- BattleSys_New: DTO copies (battle_main.c:1013-1085) ---
    battleSys->battleType = dto->battleType;

    for (i = 0; i < MAX_BATTLERS; i++) {
        battleSys->trainerInfo[i] = TrainerInfo_New(HEAP_ID_BATTLE);
        TrainerInfo_Copy(dto->trainerInfo[i], battleSys->trainerInfo[i]);
        battleSys->chatotCries[i] = dto->chatotCries[i];
    }

    battleSys->networkID = dto->networkID;

    for (i = 0; i < MAX_BATTLERS; i++) {
        battleSys->linkPlayerPositions[i] = dto->linkPlayerPositions[i];
    }

    battleSys->seedLCRNG = LCRNG_GetSeed();
    battleSys->seedRandNext = dto->seed;
    battleSys->seedDTO = dto->seed;
    battleSys->battleStatusMask = dto->battleStatusMask;
    battleSys->bag = Bag_New(HEAP_ID_BATTLE);

    Bag_Copy(dto->bag, battleSys->bag);
    battleSys->pokedex = Pokedex_New(HEAP_ID_BATTLE);
    Pokedex_Copy(dto->pokedex, battleSys->pokedex);

    battleSys->pcBoxes = dto->pcBoxes;
    battleSys->options = dto->options;
    battleSys->palPad = dto->palPad;
    battleSys->bagCursor = dto->bagCursor;
    battleSys->subscreenCursorOn = dto->subscreenCursorOn;
    battleSys->poketch = dto->poketch;
    battleSys->mapEvolutionMethod = dto->mapEvolutionMethod;
    battleSys->captureAttempt = dto->captureAttempt;
    battleSys->safariBalls = dto->countSafariBalls;
    battleSys->terrain = dto->terrain;
    battleSys->background = dto->background;
    battleSys->mapHeader = dto->mapLabelTextID;
    battleSys->time = dto->timeOfDay;
    battleSys->rulesetMask = dto->rulesetMask;
    battleSys->visitedContestHall = dto->visitedContestHall;
    battleSys->metBebe = dto->metBebe;
    battleSys->fieldWeather = dto->fieldWeather;
    battleSys->records = dto->records;

    GF_ASSERT(dto->records != NULL);

    for (i = 0; i < MAX_BATTLERS; i++) {
        battleSys->trainerIDs[i] = dto->trainerIDs[i];
        battleSys->trainers[i] = dto->trainer[i];
    }

    battleSys->battleCtx = BattleContext_New(battleSys);
    battle->battleCtx = battleSys->battleCtx;

    for (i = 0; i < MAX_BATTLERS; i++) {
        battleSys->parties[i] = Party_New(HEAP_ID_BATTLE);
    }

    // Gender fixup: operates on dto->parties (the DTO's parties), not
    // battleSys->parties. It recomputes and writes back each mon's gender
    // in the DTO before Party_Copy runs. Replicated exactly; mutating the
    // DTO here is fine, it is the source.
    for (i = 0; i < MAX_BATTLERS; i++) {
        for (slot = 0; slot < Party_GetCurrentCount(dto->parties[i]); slot++) {
            mon = Party_GetPokemonBySlotIndex(dto->parties[i], slot);
            gender = Pokemon_GetGender(mon);
            Pokemon_SetValue(mon, MON_DATA_GENDER, &gender);
        }
    }

    // --- BattleSys_New: wild singles branch (battle_main.c:1320-1360) ---
    for (i = 0; i < MAX_BATTLERS / 2; i++) {
        battlerInitData.battler = i;
        battlerInitData.battlerType = sVisibleWildBattleBattlerTypes[i];
        battleSys->battlers[i] = BattlerData_New(battleSys, &battlerInitData);
        BattlerData_SetTaskFuncs(battleSys, battleSys->battlers[i]);
    }

    battleSys->maxBattlers = i;

    for (i = 0; i < MAX_BATTLERS; i++) {
        Party_Copy(dto->parties[i], battleSys->parties[i]);

        for (slot = 0; slot < Party_GetCurrentCount(battleSys->parties[i]); slot++) {
            mon = Party_GetPokemonBySlotIndex(battleSys->parties[i], slot);

            if (Pokemon_GetValue(mon, MON_DATA_SPECIES, NULL)
                && Pokemon_GetValue(mon, MON_DATA_IS_EGG, NULL) == FALSE
                && Pokemon_GetValue(mon, MON_DATA_HP, NULL)) {
                break;
            }
        }

        BattleContext_Set(battleSys, battleSys->battleCtx, BATTLECTX_SELECTED_PARTY_SLOT, i, slot);
    }

    BattleSystem_InitPartyOrder(battleSys, battleSys->battleCtx);
    battleSys->battleInitialized = 1;

    // Phase C Step 3: create the on-map HP bar HUD now that battleMons are
    // populated. The HUD owns two healthbox sprites on the field's main
    // OAM plus a dedicated SpriteList; it is destroyed by the teardown.
    battle->hud = VisibleWildHud_New(battleSys);
    GF_ASSERT(battle->hud != NULL);

    // Phase C Step 4: create the on-map fight menu on the bottom (touch)
    // screen, now that battleMons are populated (the menu reads the lead's
    // moves and PP). The Poketch is already shut down (State 1 polled
    // IsBottomScreenDone), so the menu's Bg_InitFromTemplate for SUB_0
    // runs against a free sub screen. Destroyed by the teardown.
    battle->menu = VisibleWildMenu_New(battleSys, bgConfig);
    GF_ASSERT(battle->menu != NULL);
}

// Headless teardown: replicate the data-only half of
// BattleMain_CopyBattleSysToDTOAndFree (src/battle/battle_main.c:680-790),
// then destroy the battle heap and unload the battle overlay. The graphics
// frees are skipped: those fields are NULL in the headless setup.
// Skipped from the copy-back, with reasons:
// - sub_0202F8AC(dto): battle-recording hook; returns immediately when no
//   recording is active (gBattleRecording == NULL), always the case here.
// - BattleSystem_LoadFightOverlay(battleSys, FALSE): the overlayFlags
//   branch; overlayFlags stays FALSE in the headless flow (the driver never
//   calls LoadFightOverlay(TRUE)), and the headless flow must never call it.
// - SetScreenColorBrightness: display only.
// - BattleSystem_SetBurmyForm: Burmy form fixup; no Burmy in the demo party.
// - BattleSystem_InitCaptureAttempt: catching is Phase D.
// - Overlay_UnloadByID(overlay11) / (battle_anim): never loaded here.
static void VisibleWildBattle_Teardown(VisibleWildBattle *battle)
{
    int battlerId;
    BattleSystem *battleSys = battle->battleSys;
    FieldBattleDTO *dto = battle->dto;

    // Phase C Step 4: destroy the menu first (Window_Remove every button
    // window, Bg_ClearTilemap + Bg_FreeTilemapBuffer on SUB_0), before the
    // copy-back and before Heap_Destroy + Overlay_UnloadByID. State 3's
    // FieldSystem_InitBottomScreen re-initializes SUB_0 from scratch.
    VisibleWildMenu_Delete(battle->menu);
    battle->menu = NULL;

    // Phase C Step 3: destroy the HUD first (Sprite_Delete both sprites,
    // SpriteList_Delete + ResetChar/PlttTransferList, free the buffers),
    // before the copy-back and before Heap_Destroy + Overlay_UnloadByID.
    VisibleWildHud_Delete(battle->hud);
    battle->hud = NULL;

    dto->seed = battleSys->seedDTO;
    dto->battleStatusMask = battleSys->battleStatusMask;

    for (battlerId = 0; battlerId < MAX_BATTLERS; battlerId++) {
        Party_Copy(battleSys->parties[battlerId], dto->parties[battlerId]);
        Heap_Free(battleSys->parties[battlerId]);
        TrainerInfo_Copy(battleSys->trainerInfo[battlerId], dto->trainerInfo[battlerId]);
        Heap_Free(battleSys->trainerInfo[battlerId]);
    }

    Bag_Copy(battleSys->bag, dto->bag);
    Heap_Free(battleSys->bag);
    Pokedex_Copy(battleSys->pokedex, dto->pokedex);
    Heap_Free(battleSys->pokedex);
    dto->pcBoxes = battleSys->pcBoxes;
    dto->bagCursor = battleSys->bagCursor;
    dto->subscreenCursorOn = battleSys->subscreenCursorOn;
    dto->poketch = battleSys->poketch;
    dto->captureAttempt = battleSys->captureAttempt;
    dto->countSafariBalls = battleSys->safariBalls;
    dto->resultMask = battleSys->resultMask & (0xC0 ^ 0xFF);
    dto->caughtBattlerIdx = battleSys->caughtBattlerIdx;
    dto->leveledUpMonsMask = BattleContext_Get(battleSys, battleSys->battleCtx, BATTLECTX_LEVEL_UP_MONS, NULL);
    dto->battleRecords.totalTurns += BattleContext_Get(battleSys, battleSys->battleCtx, BATTLECTX_TOTAL_TURNS, NULL);
    dto->battleRecords.totalFainted += BattleContext_Get(battleSys, battleSys->battleCtx, BATTLECTX_TOTAL_FAINTED_FOR, BATTLER_PLAYER_1) + BattleContext_Get(battleSys, battleSys->battleCtx, BATTLECTX_TOTAL_FAINTED_FOR, BATTLER_PLAYER_2);
    dto->battleRecords.totalDamage += BattleContext_Get(battleSys, battleSys->battleCtx, BATTLECTX_TOTAL_DAMAGE_FOR, BATTLER_PLAYER_1) + BattleContext_Get(battleSys, battleSys->battleCtx, BATTLECTX_TOTAL_DAMAGE_FOR, BATTLER_PLAYER_2);
    dto->totalTurnsElapsed = BattleContext_Get(battleSys, battleSys->battleCtx, BATTLECTX_TOTAL_TURNS, NULL);
    dto->recordingStopped = battleSys->recordingStopped;

    BattleContext_Free(battleSys->battleCtx);

    for (battlerId = 0; battlerId < battleSys->maxBattlers; battlerId++) {
        BattlerData_Delete(battleSys, battleSys->battlers[battlerId], battleSys->renderMode);
    }

    LCRNG_SetSeed(battleSys->seedLCRNG);

    Heap_Free(battleSys);

    // The battle heap was created by the setup; destroy it now that
    // everything allocated from it is freed.
    Heap_Destroy(HEAP_ID_BATTLE);

    // Unload the battle overlay. The driver lives in overlay5 (resident),
    // so it keeps executing after this returns.
    Overlay_UnloadByID(FS_OVERLAY_ID(battle));
}

void FieldTask_StartVisibleWildBattle(FieldTask *task, FieldSystem *fieldSystem, FieldBattleDTO *dto)
{
    VisibleWildBattle *battle;

    // Fresh log for this battle, so a stale log from an earlier battle
    // cannot be mistaken for this one's opcodes.
    MI_CpuClear8(&sVisibleWildBattleLog, sizeof(sVisibleWildBattleLog));
    sVisibleWildBattleLog.stallCommand = -1;

    battle = Heap_Alloc(HEAP_ID_FIELD2, sizeof(VisibleWildBattle));
    MI_CpuClear8(battle, sizeof(VisibleWildBattle));
    battle->dto = dto;

    // The menu needs the field's BgConfig (fieldSystem->bgConfig) to draw
    // on BG_LAYER_SUB_0; the rest of the headless setup only needs the DTO.
    VisibleWildBattle_Setup(battle, dto, fieldSystem->bgConfig);

    FieldTask_InitCall(task, FieldTask_VisibleWildBattle, battle);
}

BOOL FieldTask_VisibleWildBattle(FieldTask *task)
{
    VisibleWildBattle *battle = FieldTask_GetEnv(task);
    BattleSystem *battleSys = battle->battleSys;
    BattleContext *battleCtx = battle->battleCtx;
    int i;
    BOOL finished;
    BOOL skipVM = FALSE;

    battle->frames++;

    // 1. INIT_COMMAND_SELECTION intercept (Phase C Step 4, CRITICAL).
    // Replicate BattleControllerPlayer_InitCommandSelection
    // (battle_controller_player.c:269-283) data-only, and SKIP
    // BattleSystem_LoadFightOverlay(battleSys, TRUE) (:281): it would load
    // trainer_ai at 0x0221FF20, inside resident overlay5, and assert
    // (CanOverlayBeLoaded GF_ASSERT). This runs BEFORE BattleContext_Main
    // and BEFORE the COMMAND_SELECTION_INPUT check below, because
    // InitCommandSelection is what sets command = COMMAND_SELECTION_INPUT.
    // All fields are accessible from overlay5 (curCommandState
    // battle_context.h:129, recordedCommandFlags :315, moveEffectsTemp/Mask
    // battle_mon.h:127-128, commandSelectionFlags struct_defs/battle_system.h:130).
    if (battleCtx->command == BATTLE_CONTROL_INIT_COMMAND_SELECTION) {
        for (i = 0; i < battleSys->maxBattlers; i++) {
            battleCtx->curCommandState[i] = 0;
            battleCtx->battleMons[i].moveEffectsTemp = battleCtx->battleMons[i].moveEffectsMask;
            battleCtx->recordedCommandFlags[i] = 0;
        }

        // Replicates BattleSystem_SetCommandSelectionFlags(battleSys, 0)
        // (battle_system.c:1137-1140), a trivial setter in the battle
        // overlay, so the field is set directly.
        battleSys->commandSelectionFlags = 0;

        // NOTE: BattleSystem_LoadFightOverlay(battleSys, TRUE) is
        // deliberately SKIPPED (see above).
        battleCtx->command = BATTLE_CONTROL_COMMAND_SELECTION_INPUT;
    }

    // 2. Command-selection intercept (Phase C Step 4). The player's choice
    // now comes from the on-map menu (touch first, D-pad fallback) instead
    // of the Step 1/2 auto-injection; the wild battler (i = 1) still gets
    // the auto-injection (first move with PP) until Step 5 replaces it
    // with the AI. While the menu is waiting, the battle stays paused at
    // COMMAND_SELECTION_INPUT and BattleContext_Main is NOT called (the
    // vanilla command-selection handler would run and read the nonexistent
    // battle subscreen). The stall detector is fed every waiting frame so
    // it never fires while the player is choosing.
    if (battleCtx->command == BATTLE_CONTROL_COMMAND_SELECTION_INPUT) {
        VisibleWildMenuResult menuResult = VisibleWildMenu_Update(battle->menu);

        // Waiting on the player is not a stall.
        battle->lastProgressFrame = battle->frames;

        if (menuResult == VISIBLE_WILD_MENU_WAITING) {
            skipVM = TRUE;
        } else if (menuResult == VISIBLE_WILD_MENU_RUN) {
            // RUN: set resultMask = PLAYER_FLED | TRY_FLEE (0x85). Do NOT
            // set command = CALC_TURN_ORDER: BattleContext_Main forces
            // command = BATTLE_CONTROL_RESULT when resultMask != 0 and
            // TRY_FLEE_WAIT is clear, and HandleResult's TRY_FLEE branch
            // ends the fight. (0x85 & 0x3F = 0x05 = PLAYER_FLED after the
            // teardown's copy-back mask.)
            battleSys->resultMask = VISIBLE_WILD_FLEE_RESULT_MASK;
        } else {
            int wildSlot = VisibleWildBattle_FirstMoveSlot(battleCtx, BATTLER_ENEMY_1);

            if (menuResult == VISIBLE_WILD_MENU_STRUGGLE) {
                // 0 PP on every move: Struggle. Set the struggling flag AND
                // inject FIGHT + CALC_TURN_ORDER; the move is resolved via
                // moveTemp = MOVE_STRUGGLE (battle_controller_player.c:1866-1867).
                battleCtx->turnFlags[BATTLER_PLAYER_1].struggling = TRUE;
                battleCtx->moveSlot[BATTLER_PLAYER_1] = 0;
                battleCtx->moveSelected[BATTLER_PLAYER_1] = MOVE_STRUGGLE;
            } else {
                // FIGHT: inject the player's menu choice.
                battleCtx->moveSlot[BATTLER_PLAYER_1] = VisibleWildMenu_GetChosenMoveSlot(battle->menu);
                battleCtx->moveSelected[BATTLER_PLAYER_1] = VisibleWildMenu_GetChosenMove(battle->menu);
            }

            battleCtx->battlerActions[BATTLER_PLAYER_1][BATTLE_ACTION_SELECTED_COMMAND] = PLAYER_INPUT_FIGHT;
            battleCtx->battlerActions[BATTLER_PLAYER_1][BATTLE_ACTION_PICK_COMMAND] = BATTLE_CONTROL_FIGHT;
            battleCtx->battlerActions[BATTLER_PLAYER_1][BATTLE_ACTION_CHOOSE_TARGET] = BATTLER_ENEMY_1;

            // Wild battler (i = 1): auto-inject the first move with PP, as
            // Steps 1-2 did. Step 5 replaces this with the AI.
            battleCtx->battlerActions[BATTLER_ENEMY_1][BATTLE_ACTION_SELECTED_COMMAND] = PLAYER_INPUT_FIGHT;
            battleCtx->battlerActions[BATTLER_ENEMY_1][BATTLE_ACTION_PICK_COMMAND] = BATTLE_CONTROL_FIGHT;
            battleCtx->moveSlot[BATTLER_ENEMY_1] = wildSlot;
            battleCtx->moveSelected[BATTLER_ENEMY_1] = battleCtx->battleMons[BATTLER_ENEMY_1].moves[wildSlot];
            battleCtx->battlerActions[BATTLER_ENEMY_1][BATTLE_ACTION_CHOOSE_TARGET] = BATTLER_PLAYER_1;

            // Record the wild's HP at the first injection only, so the log's
            // wildHPDecreased compares the end HP against the battle-start HP
            // instead of the HP at the last turn's injection.
            if (battle->commandSelectionsSeen == 0) {
                battle->wildStartHP = battleCtx->battleMons[BATTLER_ENEMY_1].curHP;
            }

            battle->commandSelectionsSeen++;
            battleCtx->command = BATTLE_CONTROL_CALC_TURN_ORDER;
        }
    }

    // 3. Pump the VM once per frame (skipped while the menu is waiting).
    if (skipVM) {
        finished = FALSE;
    } else {
        finished = BattleContext_Main(battleSys, battleCtx);
    }

    // 4. Empirical IO dispatch + ring drain. The display handlers only do
    // visual work and then clear data[0] themselves, so the stub is: log
    // the opcode, then clear data[0]. The VM self-paces via
    // battleProgressFlag; there is no server-side completion ack.
    for (i = 0; i < battleSys->maxBattlers; i++) {
        u8 opcode = battleSys->battlers[i]->data[0];

        if (opcode != BATTLE_COMMAND_NONE) {
            VisibleWildBattle_LogOpcode(opcode);
            battle->lastProgressFrame = battle->frames;

            // Fail loudly on an opcode outside the known BATTLE_COMMAND
            // enum: that means the VM wrote a corrupt value, not a real
            // command. Every value inside the enum is handled the same way
            // (log + clear), so the empirical whitelist is the set of
            // values that actually fired, read from the log after the
            // battle.
            if (opcode > BATTLE_COMMAND_CLEAR_MESSAGE_BOX) {
                sVisibleWildBattleLog.firstUnknownOpcode = opcode;
                GF_ASSERT(FALSE);
            }

            // BATTLE_COMMAND_SUBMIT_RESULT is the one opcode with a data
            // side effect that matters headlessly: it sets resultMask from
            // the party HP totals (WIN, LOSE, or DRAW). Run the replication
            // instead of just clearing data[0]; every other opcode is
            // display-only and is stubbed with log + clear.
            if (opcode == BATTLE_COMMAND_SUBMIT_RESULT) {
                VisibleWildBattle_SubmitResult(battleSys, battleSys->battlers[i]);
            } else {
                battleSys->battlers[i]->data[0] = BATTLE_COMMAND_NONE;
            }
        }
    }

    BattleController_TryRecvLocalMessage(battleSys, COMM_RECIPIENT_CLIENT);
    BattleController_TryRecvLocalMessage(battleSys, COMM_RECIPIENT_SERVER);
    for (i = 0; i < battleSys->maxBattlers; i++) {
        if (battleCtx->ioBuffer[i][0] != 0) {
            battleCtx->ioBuffer[i][0] = 0;
        }
    }

    // 4b. Phase C Step 3: pump the HUD (SpriteList_Update + per-frame
    // curHP change polling). This is the ONLY HUD redraw trigger; the HUD
    // never triggers off an IO opcode.
    VisibleWildHud_Update(battle->hud);

    // 5. Progress tracking: a command change or an HP change also counts.
    if (battleCtx->command != battle->prevCommand
        || battleCtx->battleMons[BATTLER_PLAYER_1].curHP != battle->prevPlayerHP
        || battleCtx->battleMons[BATTLER_ENEMY_1].curHP != battle->prevWildHP) {
        battle->lastProgressFrame = battle->frames;
        battle->prevCommand = battleCtx->command;
        battle->prevPlayerHP = battleCtx->battleMons[BATTLER_PLAYER_1].curHP;
        battle->prevWildHP = battleCtx->battleMons[BATTLER_ENEMY_1].curHP;
    }

    // 6. Battle ended (BattleContext_Main returned TRUE at END_WAIT).
    if (finished) {
        VisibleWildBattle_Finish(battle, battle->commandSelectionsSeen >= 1, TRUE);
        VisibleWildBattle_Teardown(battle);
        Heap_Free(battle);
        return TRUE;
    }

    // 7. Stall: no progress for VISIBLE_WILD_BATTLE_STALL_FRAMES. Record
    // the stall point in the log, then fail loudly. This is the go/no-go
    // failure: the VM cannot be driven headlessly past this point.
    if (battle->frames - battle->lastProgressFrame > VISIBLE_WILD_BATTLE_STALL_FRAMES) {
        sVisibleWildBattleLog.stallCommand = battleCtx->command;
        sVisibleWildBattleLog.stallData0[0] = battleSys->battlers[0]->data[0];
        sVisibleWildBattleLog.stallData0[1] = battleSys->battlers[1]->data[0];
        sVisibleWildBattleLog.frames = battle->frames;
        GF_ASSERT(FALSE);
    }

    return FALSE;
}
