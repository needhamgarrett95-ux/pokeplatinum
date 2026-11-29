#include "encounter.h"

#include <nitro.h>

#include "constants/battle.h"
#include "constants/field/script_ranges.h"
#include "constants/fieldmap.h"
#include "constants/heap.h"
#include "constants/pokemon.h"
#include "generated/game_records.h"
#include "generated/trainer_score_events.h"

#include "struct_decls/tv_broadcast.h"

#include "field/field_system.h"
#include "overlay005/ov5_021D5BC0.h"
#include "overlay005/visible_wild_spawner.h"
#include "overlay005/visible_wild_battle.h"
#include "overlay006/roamer_after_battle.h"
#include "overlay006/wild_encounters.h"
#include "savedata/save_table.h"

#include "battle_regulation.h"
#include "catching_show.h"
#include "communication_information.h"
#include "dexmode_checker.h"
#include "enc_effects.h"
#include "enums.h"
#include "evolution.h"
#include "field_battle_data_transfer.h"
#include "field_comm_manager.h"
#include "field_map_change.h"
#include "field_overworld_state.h"
#include "field_task.h"
#include "field_transition.h"
#include "game_overlay.h"
#include "game_records.h"
#include "heap.h"
#include "item_use_pokemon.h"
#include "journal.h"
#include "location.h"
#include "map_object.h"
#include "party.h"
#include "pc_boxes.h"
#include "pokemon.h"
#include "pokeradar.h"
#include "save_player.h"
#include "script_manager.h"
#include "sound.h"
#include "system_flags.h"
#include "system_vars.h"
#include "trainer_data.h"
#include "tv_segment.h"
#include "unk_0202F1D4.h"
#include "unk_0203D1B8.h"
#include "unk_020528D0.h"
#include "vars_flags.h"

FS_EXTERN_OVERLAY(overlay7);

typedef struct Encounter {
    int *resultMaskPtr;
    int introEffectID;
    int battleBGM;
    int unk_0C;
    FieldBattleDTO *dto;
} Encounter;

typedef struct WildEncounter {
    int state;
    int introEffectID;
    int battleBGM;
    int *resultMaskPtr;
    FieldBattleDTO *dto;
    // Phase C Step 6: post-battle evolution sub-state (visible-wild only).
    // VISIBLE_WILD_EVO_INACTIVE (0) when no evolution is in progress.
    int evoState;
    int evoSlot; // party slot of the mon currently evolving
    int evoType; // evolution method/type from FindEvolvingPartyMember
    u16 evoTargetSpecies; // target species for the current evolution
    EvolutionData *evoData; // EvolutionData* from Evolution_Begin (NULL outside WAIT)
    BOOL evoMapStopped; // TRUE once FieldTransition_FinishMap has stopped the map
} WildEncounter;

static Encounter *NewEncounter(FieldBattleDTO *dto, int introEffectID, int battleBGM, int *resultMaskPtr);
static WildEncounter *NewWildEncounter(FieldBattleDTO *dto, int introEffectID, int battleBGM, int *resultMaskPtr);
static void FreeEncounter(Encounter *encounter);
static void FreeWildEncounter(WildEncounter *encounter);

static void CallBattleTask(FieldTask *task, FieldBattleDTO *dto);
static BOOL CheckPlayerWonEncounter(Encounter *encounter);
static void UpdateFieldSystemFromDTO(const FieldBattleDTO *dto, FieldSystem *fieldSystem);
static void StartEncounter(FieldTask *task, FieldBattleDTO *dto, int introEffectID, int battleBGM, int *resultMaskPtr);
static void SetLinkBattleResult(int resultMask, FieldSystem *fieldSystem);
static int sub_020516C8(const BattleRegulation *regulation, int battleType);
static void UpdateGameRecords(FieldSystem *fieldSystem, FieldBattleDTO *dto);
static void UpdateJournal(FieldSystem *fieldSystem, FieldBattleDTO *dto);

static BOOL FieldTask_RunBattle(FieldTask *task);
static BOOL FieldTask_Encounter(FieldTask *task);
static BOOL FieldTask_LinkEncounter(FieldTask *task);
static BOOL FieldTask_WiFiEncounter(FieldTask *task);
static BOOL FieldTask_SafariEncounter(FieldTask *task);
static BOOL FieldTask_PalParkEncounter(FieldTask *task);
static BOOL FieldTask_CatchingTutorialEncounter(FieldTask *task);
static BOOL FieldTask_LinkEncounterWithRecording(FieldTask *task);
static BOOL FieldTask_WildEncounter(FieldTask *task);

static BOOL FieldTask_RunBattle(FieldTask *task)
{
    FieldSystem *fieldSystem = FieldTask_GetFieldSystem(task);
    FieldBattleDTO *dto = FieldTask_GetEnv(task);
    int *state = FieldTask_GetState(task);

    switch (*state) {
    case 0:
        FieldSystem_StartBattleProcess(fieldSystem, dto);
        (*state)++;
        break;

    case 1:
        if (FieldSystem_IsRunningApplication(fieldSystem)) {
            break;
        }

        return TRUE;
    }

    return FALSE;
}

static void CallBattleTask(FieldTask *task, FieldBattleDTO *dto)
{
    FieldTask_InitCall(task, FieldTask_RunBattle, dto);
}

static Encounter *NewEncounter(FieldBattleDTO *dto, int introEffectID, int battleBGM, int *resultMaskPtr)
{
    Encounter *encounter = Heap_AllocAtEnd(HEAP_ID_FIELD2, sizeof(Encounter));
    encounter->resultMaskPtr = resultMaskPtr;
    if (resultMaskPtr != NULL) {
        *resultMaskPtr = BATTLE_IN_PROGRESS;
    }

    encounter->introEffectID = introEffectID;
    encounter->battleBGM = battleBGM;
    encounter->dto = dto;

    return encounter;
}

static void FreeEncounter(Encounter *encounter)
{
    FieldBattleDTO_Free(encounter->dto);
    Heap_Free(encounter);
}

static BOOL CheckPlayerWonEncounter(Encounter *encounter)
{
    if (encounter->resultMaskPtr != NULL) {
        *(encounter->resultMaskPtr) = encounter->dto->resultMask;
    }

    return CheckPlayerWonBattle(encounter->dto->resultMask);
}

static void UpdateFieldSystemFromDTO(const FieldBattleDTO *dto, FieldSystem *fieldSystem)
{
    if (dto->battleType & BATTLE_TYPE_DEBUG) {
        return;
    }

    FieldBattleDTO_UpdateFieldSystem(dto, fieldSystem);
}

static BOOL FieldTask_Encounter(FieldTask *task)
{
    FieldSystem *fieldSystem = FieldTask_GetFieldSystem(task);
    Encounter *encounter = FieldTask_GetEnv(task);
    int *state = FieldTask_GetState(task);

    switch (*state) {
    case 0:
        MapObjectMan_PauseAllMovement(fieldSystem->mapObjMan);
        FieldTransition_StartEncounterEffect(task, encounter->introEffectID, encounter->battleBGM);
        (*state)++;
        break;

    case 1:
        FieldTransition_FinishMap(task);
        (*state)++;
        break;

    case 2:
        CallBattleTask(task, encounter->dto);
        (*state)++;
        break;

    case 3:
        UpdateFieldSystemFromDTO(encounter->dto, fieldSystem);

        if (encounter->dto->battleType == BATTLE_TYPE_WILD_MON
            || encounter->dto->battleType == BATTLE_TYPE_ROAMER
            || encounter->dto->battleType == BATTLE_TYPE_AI_PARTNER) {
            TVSegment_Save_CatchThatPokemonShow(fieldSystem, encounter->dto->captureAttempt, encounter->dto->resultMask);
        }

        if (CheckPlayerWonEncounter(encounter) == FALSE) {
            FreeEncounter(encounter);
            return TRUE;
        }

        if (SystemFlag_CheckHasPartner(SaveData_GetVarsFlags(fieldSystem->saveData))) {
            Party_HealAllMembers(SaveData_GetParty(fieldSystem->saveData));
        }

        UpdateGameRecords(fieldSystem, encounter->dto);
        UpdateJournal(fieldSystem, encounter->dto);
        SystemVars_SetTotalTurnsForLastBattle(SaveData_GetVarsFlags(fieldSystem->saveData), encounter->dto->totalTurnsElapsed);
        FieldTransition_StartMap(task);
        (*state)++;
        break;

    case 4:
        MapObjectMan_UnpauseAllMovement(fieldSystem->mapObjMan);
        FieldTransition_FadeIn(task);
        (*state)++;
        break;

    case 5:
        FreeEncounter(encounter);
        return TRUE;
        break;
    }

    return FALSE;
}

static void StartEncounter(FieldTask *task, FieldBattleDTO *dto, int introEffectID, int battleBGM, int *resultMaskPtr)
{
    Encounter *encounter = NewEncounter(dto, introEffectID, battleBGM, resultMaskPtr);
    FieldTask_InitCall(task, FieldTask_Encounter, encounter);
}

static void SetLinkBattleResult(int resultMask, FieldSystem *fieldSystem)
{
    switch (resultMask & 0xF) {
    case BATTLE_RESULT_WIN:
    case BATTLE_RESULT_ENEMY_FLED:
        sub_020331B4(fieldSystem->saveData, 1);
        break;

    case BATTLE_RESULT_LOSE:
    case BATTLE_RESULT_PLAYER_FLED:
        sub_020331B4(fieldSystem->saveData, -1);
        break;
    }
}

static BOOL FieldTask_LinkEncounter(FieldTask *task)
{
    FieldSystem *fieldSystem = FieldTask_GetFieldSystem(task);
    Encounter *encounter = FieldTask_GetEnv(task);
    int *state = FieldTask_GetState(task);

    switch (*state) {
    case 0:
        FieldTransition_StartEncounterEffect(task, encounter->introEffectID, encounter->battleBGM);
        (*state)++;
        break;

    case 1:
        FieldTransition_FinishMap(task);
        (*state)++;
        break;

    case 2:
        CallBattleTask(task, encounter->dto);
        (*state)++;
        break;

    case 3:
        SetLinkBattleResult(encounter->dto->resultMask, fieldSystem);
        FieldBattleDTO_UpdatePokedex(encounter->dto, fieldSystem);

        GameRecords *records = SaveData_GetGameRecords(fieldSystem->saveData);
        GameRecords_IncrementTrainerScore(records, TRAINER_SCORE_EVENT_FOUGHT_LINK_BATTLE);

        FieldTransition_StartMap(task);
        (*state)++;
        break;

    case 4:
    case 5:
        FreeEncounter(encounter);
        return TRUE;
    }

    return FALSE;
}

static BOOL FieldTask_WiFiEncounter(FieldTask *task)
{
    FieldSystem *fieldSystem = FieldTask_GetFieldSystem(task);
    Encounter *encounter = FieldTask_GetEnv(task);
    int *state = FieldTask_GetState(task);

    switch (*state) {
    case 0:
        Sound_SetScene(SOUND_SCENE_NONE);
        Sound_SetSceneAndPlayBGM(SOUND_SCENE_BATTLE, encounter->battleBGM, 1);
        CallBattleTask(task, encounter->dto);
        (*state)++;
        break;

    case 1:
        SetLinkBattleResult(encounter->dto->resultMask, fieldSystem);
        FieldBattleDTO_UpdatePokedex(encounter->dto, fieldSystem);

        GameRecords *records = SaveData_GetGameRecords(fieldSystem->saveData);
        GameRecords_IncrementTrainerScore(records, TRAINER_SCORE_EVENT_FOUGHT_LINK_BATTLE);

        (*state)++;
        break;

    case 2:
        FreeEncounter(encounter);
        BattleRecording_Free();
        return TRUE;
    }

    return FALSE;
}

static WildEncounter *NewWildEncounter(FieldBattleDTO *dto, int introEffectID, int battleBGM, int *resultMaskPtr)
{
    WildEncounter *encounter = Heap_AllocAtEnd(HEAP_ID_FIELD2, sizeof(WildEncounter));
    encounter->resultMaskPtr = resultMaskPtr;

    if (resultMaskPtr != NULL) {
        *resultMaskPtr = BATTLE_IN_PROGRESS;
    }

    encounter->introEffectID = introEffectID;
    encounter->battleBGM = battleBGM;
    encounter->dto = dto;
    encounter->state = 0;

    // Phase C Step 6: NewWildEncounter does NOT zero the struct (it sets
    // fields individually), so the evolution fields must be initialized
    // explicitly, or evoState would hold heap garbage and the top-of-State-3
    // dispatch would misbehave.
    encounter->evoState = 0; // VISIBLE_WILD_EVO_INACTIVE
    encounter->evoSlot = 0;
    encounter->evoType = 0;
    encounter->evoTargetSpecies = SPECIES_NONE;
    encounter->evoData = NULL;
    encounter->evoMapStopped = FALSE;

    return encounter;
}

static void FreeWildEncounter(WildEncounter *encounter)
{
    FieldBattleDTO_Free(encounter->dto);
    Heap_Free(encounter);
}

void Encounter_NewVsWild(FieldSystem *fieldSystem, FieldBattleDTO *dto)
{
    if (SystemFlag_CheckSafariGameActive(SaveData_GetVarsFlags(fieldSystem->saveData)) != FALSE) {
        Encounter *encounter = NewEncounter(dto, EncEffects_CutInEffect(dto), EncEffects_BGM(dto), NULL);
        FieldSystem_CreateTask(fieldSystem, FieldTask_SafariEncounter, encounter);
    } else {
        WildEncounter *encounter = NewWildEncounter(dto, EncEffects_CutInEffect(dto), EncEffects_BGM(dto), NULL);
        FieldSystem_CreateTask(fieldSystem, FieldTask_WildEncounter, encounter);
    }
}

void Encounter_StartVsWild(FieldSystem *fieldSystem, FieldTask *task, FieldBattleDTO *dto)
{
    if (SystemFlag_CheckSafariGameActive(SaveData_GetVarsFlags(fieldSystem->saveData)) != FALSE) {
        Encounter *encounter = NewEncounter(dto, EncEffects_CutInEffect(dto), EncEffects_BGM(dto), NULL);
        FieldTask_InitJump(task, FieldTask_SafariEncounter, encounter);
    } else {
        WildEncounter *encounter = NewWildEncounter(dto, EncEffects_CutInEffect(dto), EncEffects_BGM(dto), NULL);
        FieldTask_InitJump(task, FieldTask_WildEncounter, encounter);
    }
}

// Phase C Step 6: post-battle evolution sub-states (visible-wild only).
// Replicates the vanilla CHECK_EVOLUTION / WAIT_FOR_EVOLUTION loop
// (battle_main.c:274-300), with the FinishMap / StartMap wrap that the
// visible-wild path needs: Evolution_Begin clears the hardware BG palettes
// and Evolution_Free does not restore them, and State 3 skips StartMap for
// visible wilds (the map was never torn down), so without the wrap the
// field's palettes would stay cleared after an evolution. The wrap is
// vanilla-proven (capsule_menu, contest, egg_hatch use the same
// FinishMap / app / StartMap pattern).
//
// FieldTransition_FinishMap / StartMap are ASYNC: they call
// FieldTask_InitCall with a wait function, which suspends this task until
// the map stops / starts. The sub-state is advanced BEFORE returning, so
// when the task resumes (State 3 re-runs from the top), the top-of-State-3
// dispatch sends it straight to the next sub-state instead of re-running
// the one-time State 3 work. Evolution_Begin is never called in the same
// frame as FinishMap.
enum VisibleWildEvoState {
    VISIBLE_WILD_EVO_INACTIVE = 0, // no evolution in progress
    VISIBLE_WILD_EVO_CHECK, // find the next evolving mon
    VISIBLE_WILD_EVO_FINISH_MAP, // FinishMap called; resume at BEGIN when the map stops
    VISIBLE_WILD_EVO_BEGIN, // Heap_Create + Evolution_Begin
    VISIBLE_WILD_EVO_WAIT, // poll Evolution_IsDone
    VISIBLE_WILD_EVO_START_MAP, // StartMap called; resume at DONE when the map restarts
    VISIBLE_WILD_EVO_DONE, // done; State 3 advances to State 4
};

// Phase C Step 6: run one step of the post-battle evolution flow. Returns
// TRUE when the flow is complete (no evolution, or every evolution done and
// the map restarted), FALSE while it is still active. Called from State 3:
// once on first entry (after the win check and the DTO update), and on
// every re-entry while evoState != INACTIVE (the top-of-State-3 dispatch).
static BOOL VisibleWildEvo_Update(WildEncounter *encounter, FieldTask *task)
{
    FieldBattleDTO *dto = encounter->dto;

    switch (encounter->evoState) {
    case VISIBLE_WILD_EVO_CHECK: {
        // Find the next evolving mon. The replication consumes
        // dto->leveledUpMonsMask (each call clears the next set bit), so
        // calling it again after an evolution continues from the next bit.
        encounter->evoTargetSpecies = VisibleWild_FindEvolvingPartyMember(dto, &encounter->evoSlot, &encounter->evoType);

        if (encounter->evoTargetSpecies == SPECIES_NONE) {
            // No more evolving mons. If the map was stopped for an
            // evolution, restart it; otherwise there is nothing to do.
            if (encounter->evoMapStopped) {
                encounter->evoState = VISIBLE_WILD_EVO_START_MAP;
            } else {
                encounter->evoState = VISIBLE_WILD_EVO_DONE;
            }
        } else if (encounter->evoMapStopped) {
            // The map is already stopped (a previous evolution in this
            // same battle); begin the next evolution directly.
            encounter->evoState = VISIBLE_WILD_EVO_BEGIN;
        } else {
            encounter->evoState = VISIBLE_WILD_EVO_FINISH_MAP;
        }
        break;
    }

    case VISIBLE_WILD_EVO_FINISH_MAP:
        FieldTransition_FinishMap(task);
        encounter->evoMapStopped = TRUE;
        encounter->evoState = VISIBLE_WILD_EVO_BEGIN;
        break;

    case VISIBLE_WILD_EVO_BEGIN: {
        Pokemon *mon = Party_GetPokemonBySlotIndex(dto->parties[0], encounter->evoSlot);

        Heap_Create(HEAP_ID_APPLICATION, HEAP_ID_EVOLUTION, HEAP_SIZE_EVOLUTION);
        encounter->evoData = Evolution_Begin(dto->parties[0], mon, encounter->evoTargetSpecies, dto->options, dto->visitedContestHall, dto->pokedex, dto->bag, dto->records, dto->poketch, encounter->evoType, 0x1 | 0x2, HEAP_ID_EVOLUTION);
        encounter->evoState = VISIBLE_WILD_EVO_WAIT;
        break;
    }

    case VISIBLE_WILD_EVO_WAIT:
        if (Evolution_IsDone(encounter->evoData) == TRUE) {
            Evolution_Free(encounter->evoData);
            encounter->evoData = NULL;
            Heap_Destroy(HEAP_ID_EVOLUTION);
            // Loop back to check the next bit in leveledUpMonsMask.
            encounter->evoState = VISIBLE_WILD_EVO_CHECK;
        }
        break;

    case VISIBLE_WILD_EVO_START_MAP:
        FieldTransition_StartMap(task);
        encounter->evoMapStopped = FALSE;
        encounter->evoState = VISIBLE_WILD_EVO_DONE;
        break;

    case VISIBLE_WILD_EVO_DONE:
        encounter->evoState = VISIBLE_WILD_EVO_INACTIVE;
        return TRUE;

    default:
        // INACTIVE (or an impossible state): nothing to do.
        encounter->evoState = VISIBLE_WILD_EVO_INACTIVE;
        return TRUE;
    }

    return FALSE;
}

static BOOL FieldTask_WildEncounter(FieldTask *task)
{
    FieldSystem *fieldSystem = FieldTask_GetFieldSystem(task);
    WildEncounter *encounter = FieldTask_GetEnv(task);

    switch (encounter->state) {
    case 0:
        MapObjectMan_PauseAllMovement(fieldSystem->mapObjMan);
        GameRecords_IncrementRecordValue(SaveData_GetGameRecords(fieldSystem->saveData), RECORD_WILD_BATTLES_FOUGHT);
        FieldTransition_StartEncounterEffect(task, encounter->introEffectID, encounter->battleBGM);

        // Visible-wild fight (Phase C Step 0): the map stays up, so the
        // battle overlay must be loaded into a clear range. Unload overlay7
        // and start the bottom-screen shutdown exactly once, here on the
        // transition into State 1. State 1 polls for the shutdown to finish
        // before the battle overlay is loaded. Keyed on the spawner so every
        // vanilla battle is unaffected.
        if (fieldSystem->visibleWildSpawner != NULL && fieldSystem->visibleWildSpawner->battleActive) {
            Overlay_UnloadByID(FS_OVERLAY_ID(overlay7));
            FieldSystem_EndBottomScreen(fieldSystem);
        }

        encounter->state++;
        break;

    case 1:
        // Visible-wild fight (Phase C Step 0): the map stays up, so there is
        // no FinishMap here. Wait in this state until the bottom screen is
        // fully shut down; by then overlay7, the Poketch slot, and any
        // active Poketch app are all unloaded, so [0x0224B520, 0x02280FC0)
        // is clear for the battle overlay. Only then advance to State 2.
        if (fieldSystem->visibleWildSpawner != NULL && fieldSystem->visibleWildSpawner->battleActive) {
            if (FieldSystem_IsBottomScreenDone(fieldSystem)) {
                encounter->state++;
            }

            break;
        }

        FieldTransition_FinishMap(task);
        encounter->state++;
        break;

    case 2:
        // Visible-wild fight (Phase C Step 1): drive the battle headlessly
        // on the map instead of starting the battle application. The driver
        // lives in overlay5 (resident) and returns TRUE to State 3 when one
        // turn has resolved or the battle has ended. Vanilla battles still
        // go through CallBattleTask.
        if (fieldSystem->visibleWildSpawner != NULL && fieldSystem->visibleWildSpawner->battleActive) {
            FieldTask_StartVisibleWildBattle(task, fieldSystem, encounter->dto);
        } else {
            CallBattleTask(task, encounter->dto);
        }
        encounter->state++;
        break;

    case 3:
        // Phase C Step 6: if a post-battle evolution flow is in progress,
        // run ONLY the evolution sub-state machine. State 3 re-runs from
        // the top whenever the task resumes after a FieldTransition wait
        // (FinishMap / StartMap suspend via FieldTask_InitCall), so the
        // one-time work below (overlay7 reload, DTO update, win check,
        // records, journal) must NOT re-run. When the flow returns TRUE,
        // advance to State 4 (the map was already restarted by the flow,
        // so the StartMap/skip below is bypassed).
        if (encounter->evoState != VISIBLE_WILD_EVO_INACTIVE) {
            if (VisibleWildEvo_Update(encounter, task)) {
                encounter->state++;
            }
            break;
        }

        // Visible-wild fight (Phase C Step 2): the headless driver has
        // already torn down the battle by now (it unloads the battle overlay
        // and destroys HEAP_ID_BATTLE in its own teardown before returning
        // TRUE to State 3), so reload overlay7 and restore the bottom
        // screen. This runs first in State 3 so it happens on every exit:
        // win, flee, catch, and the lose-to-blackout jump below. Never
        // FieldSystem_EnablePoketch here: that is the one-time obtain flow,
        // not the reload.
        if (fieldSystem->visibleWildSpawner != NULL && fieldSystem->visibleWildSpawner->battleActive) {
            Overlay_LoadByID(FS_OVERLAY_ID(overlay7), OVERLAY_LOAD_ASYNC);
            FieldSystem_InitBottomScreen(fieldSystem);
        }

        UpdateFieldSystemFromDTO(encounter->dto, fieldSystem);
        TVSegment_Save_CatchThatPokemonShow(fieldSystem, encounter->dto->captureAttempt, encounter->dto->resultMask);

        if (CheckPlayerWonBattle(encounter->dto->resultMask) == 0) {
            FreeWildEncounter(encounter);
            RadarChain_Clear(fieldSystem->chain);
            FieldTask_InitJump(task, FieldTask_BlackOutFromBattle, NULL);
            return FALSE;
        }

        if (SystemFlag_CheckHasPartner(SaveData_GetVarsFlags(fieldSystem->saveData))) {
            Party_HealAllMembers(SaveData_GetParty(fieldSystem->saveData));
        }

        UpdateGameRecords(fieldSystem, encounter->dto);
        UpdateJournal(fieldSystem, encounter->dto);

        if (GetRadarChainActive(fieldSystem->chain)) {
            if (sub_02069798(fieldSystem->chain)) {
                if (encounter->dto->resultMask != BATTLE_RESULT_WIN
                    && encounter->dto->resultMask != BATTLE_RESULT_CAPTURED_MON) {
                    RadarChain_Clear(fieldSystem->chain);
                }
            } else {
                RadarChain_Clear(fieldSystem->chain);
            }
        }

        // Phase C Step 6: on a visible-wild win with leveled-up mons, run
        // the post-battle evolution flow. This runs after the win check
        // above (evolution only on a win) and after the DTO update, so
        // dto->leveledUpMonsMask (set by the driver's Teardown) is
        // populated. If the flow is still active (waiting on FinishMap,
        // the evolution app, or StartMap), stay in State 3; the
        // top-of-State-3 dispatch above resumes it. If it completes
        // immediately (no evolving mon), fall through to the normal
        // State 3 end below.
        if (fieldSystem->visibleWildSpawner != NULL && fieldSystem->visibleWildSpawner->battleActive
            && encounter->dto->leveledUpMonsMask != 0) {
            encounter->evoState = VISIBLE_WILD_EVO_CHECK;
            if (!VisibleWildEvo_Update(encounter, task)) {
                break;
            }
        }

        // Visible-wild fight: the map was never torn down (no FinishMap ran
        // in State 1), so StartMap would assert (it requires no parent
        // process). The overlay7 + bottom-screen reload above is the whole
        // restart; skip StartMap.
        if (fieldSystem->visibleWildSpawner == NULL || !fieldSystem->visibleWildSpawner->battleActive) {
            FieldTransition_StartMap(task);
        }

        encounter->state++;
        break;

    case 4:
        RoamerAfterBattle_UpdateRoamers(fieldSystem, encounter->dto);

        // Post-battle cleanup for a visible-wild fight (Phase B). No-op for
        // every vanilla wild battle: battleActive is only set by the
        // visible-wild trigger, and visibleWildSpawner is NULL off Route 201.
        if (fieldSystem->visibleWildSpawner != NULL) {
            VisibleWildSpawner_OnBattleEnded(fieldSystem->visibleWildSpawner, encounter->dto->resultMask);
        }

        FieldTransition_FadeIn(task);
        encounter->state++;
        break;

    case 5:
        if (GetRadarChainActive(fieldSystem->chain)) {
            SetupGrassPatches(fieldSystem, encounter->dto->resultMask, fieldSystem->chain);
            FieldSystem_CreateShakingRadarPatches(fieldSystem, fieldSystem->chain);
        }

        encounter->state++;
        break;

    case 6:
        if (sub_02069690(fieldSystem->chain)) {
            MapObjectMan_UnpauseAllMovement(fieldSystem->mapObjMan);
            FreeWildEncounter(encounter);
            return TRUE;
        }
        break;
    }

    return FALSE;
}

static BOOL FieldTask_SafariEncounter(FieldTask *task)
{
    FieldSystem *fieldSystem = FieldTask_GetFieldSystem(task);
    Encounter *encounter = FieldTask_GetEnv(task);
    int *state = FieldTask_GetState(task);
    u16 *ballCount = FieldOverworldState_GetSafariBallCount(SaveData_GetFieldOverworldState(fieldSystem->saveData));

    switch (*state) {
    case 0:
        MapObjectMan_PauseAllMovement(fieldSystem->mapObjMan);
        GameRecords_IncrementRecordValue(SaveData_GetGameRecords(fieldSystem->saveData), RECORD_WILD_BATTLES_FOUGHT);
        FieldTransition_StartEncounterEffect(task, encounter->introEffectID, encounter->battleBGM);
        (*state)++;
        break;

    case 1:
        FieldTransition_FinishMap(task);
        (*state)++;
        break;

    case 2:
        CallBattleTask(task, encounter->dto);
        (*state)++;
        break;

    case 3:
        UpdateFieldSystemFromDTO(encounter->dto, fieldSystem);

        if (encounter->dto->resultMask == BATTLE_RESULT_CAPTURED_MON) {
            TVBroadcast *broadcast = SaveData_GetTVBroadcast(fieldSystem->saveData);
            Pokemon *caughtMon = Party_GetPokemonBySlotIndex(encounter->dto->parties[1], 0);

            TVBroadcast_UpdateSafariGameData(broadcast, caughtMon);
        }

        UpdateGameRecords(fieldSystem, encounter->dto);

        if (*ballCount == 0 && encounter->dto->resultMask != BATTLE_RESULT_CAPTURED_MON) {
            Location *location = FieldOverworldState_GetSpecialLocation(SaveData_GetFieldOverworldState(fieldSystem->saveData));
            FieldTask_ChangeMapByLocation(task, location);
        }

        UpdateJournal(fieldSystem, encounter->dto);
        (*state)++;
        break;

    case 4:
        FieldTransition_StartMap(task);
        (*state)++;
        break;

    case 5:
        MapObjectMan_UnpauseAllMovement(fieldSystem->mapObjMan);
        FieldTransition_FadeIn(task);
        (*state)++;
        break;

    case 6:
        if (*ballCount == 0) {
            if (encounter->dto->resultMask == BATTLE_RESULT_CAPTURED_MON) {
                ScriptManager_Start(task, SCRIPT_ID(SAFARI_GAME, 2), NULL, NULL);
            } else {
                ScriptManager_Start(task, SCRIPT_ID(SAFARI_GAME, 9), NULL, NULL);
            }
        } else {
            PCBoxes *pcBoxes = SaveData_GetPCBoxes(fieldSystem->saveData);
            Party *party = SaveData_GetParty(fieldSystem->saveData);

            if (PCBoxes_FirstEmptyBox(pcBoxes) == MAX_PC_BOXES && Party_GetCurrentCount(party) == MAX_PARTY_SIZE) {
                ScriptManager_Start(task, SCRIPT_ID(SAFARI_GAME, 22), NULL, NULL);
            }
        }

        (*state)++;
        break;

    case 7:
        FreeEncounter(encounter);
        return TRUE;
    }

    return FALSE;
}

void Encounter_NewVsHoneyTree(FieldTask *task, int *resultMaskPtr)
{
    FieldBattleDTO *dto;
    FieldSystem *fieldSystem = FieldTask_GetFieldSystem(task);
    RadarChain_Clear(fieldSystem->chain);

    dto = FieldBattleDTO_New(HEAP_ID_FIELD2, BATTLE_TYPE_WILD_MON);
    FieldBattleDTO_Init(dto, fieldSystem);

    dto->background = BACKGROUND_PLAIN;
    dto->terrain = TERRAIN_PLAIN;

    CreateWildMon_HoneyTree(fieldSystem, dto);

    GameRecords_IncrementRecordValue(SaveData_GetGameRecords(fieldSystem->saveData), RECORD_WILD_BATTLES_FOUGHT);
    StartEncounter(task, dto, EncEffects_CutInEffect(dto), EncEffects_BGM(dto), resultMaskPtr);
}

void Encounter_NewVsSpeciesAtLevel(FieldTask *task, u16 species, u8 level, int *resultMaskPtr, BOOL isLegendary)
{
    FieldBattleDTO *dto;
    FieldSystem *fieldSystem = FieldTask_GetFieldSystem(task);
    RadarChain_Clear(fieldSystem->chain);

    dto = FieldBattleDTO_New(HEAP_ID_FIELD2, BATTLE_TYPE_WILD_MON);
    FieldBattleDTO_Init(dto, fieldSystem);

    CreateWildMon_Scripted(fieldSystem, species, level, dto);

    if (isLegendary) {
        dto->battleStatusMask |= BATTLE_STATUS_LEGENDARY;
    }

    GameRecords_IncrementRecordValue(SaveData_GetGameRecords(fieldSystem->saveData), RECORD_WILD_BATTLES_FOUGHT);
    StartEncounter(task, dto, EncEffects_CutInEffect(dto), EncEffects_BGM(dto), resultMaskPtr);
}

void Encounter_NewFatefulVsSpeciesAtLevel(FieldTask *taskMan, u16 species, u8 level, int *resultMaskPtr, BOOL isLegendary)
{
    FieldBattleDTO *dto;
    FieldSystem *fieldSystem = FieldTask_GetFieldSystem(taskMan);
    RadarChain_Clear(fieldSystem->chain);

    dto = FieldBattleDTO_New(HEAP_ID_FIELD2, BATTLE_TYPE_WILD_MON);
    FieldBattleDTO_Init(dto, fieldSystem);

    CreateWildMon_Scripted(fieldSystem, species, level, dto);

    BOOL tmp = TRUE;
    Pokemon *wildMon = Party_GetPokemonBySlotIndex(dto->parties[BATTLER_ENEMY_1], 0);
    Pokemon_SetValue(wildMon, MON_DATA_FATEFUL_ENCOUNTER, &tmp);

    if (isLegendary) {
        dto->battleStatusMask |= BATTLE_STATUS_LEGENDARY;
    }

    GameRecords_IncrementRecordValue(SaveData_GetGameRecords(fieldSystem->saveData), RECORD_WILD_BATTLES_FOUGHT);
    StartEncounter(taskMan, dto, EncEffects_CutInEffect(dto), EncEffects_BGM(dto), resultMaskPtr);
}

static BOOL FieldTask_PalParkEncounter(FieldTask *task)
{
    FieldSystem *fieldSystem = FieldTask_GetFieldSystem(task);
    Encounter *encounter = FieldTask_GetEnv(task);
    int *state = FieldTask_GetState(task);

    switch (*state) {
    case 0:
        MapObjectMan_PauseAllMovement(fieldSystem->mapObjMan);
        GameRecords_IncrementRecordValue(SaveData_GetGameRecords(fieldSystem->saveData), RECORD_WILD_BATTLES_FOUGHT);
        FieldTransition_StartEncounterEffect(task, encounter->introEffectID, encounter->battleBGM);
        (*state)++;
        break;

    case 1:
        FieldTransition_FinishMap(task);
        (*state)++;
        break;

    case 2:
        CallBattleTask(task, encounter->dto);
        (*state)++;
        break;

    case 3:
        UpdateFieldSystemFromDTO(encounter->dto, fieldSystem);
        FieldSystem_UpdateCatchingShowResult(fieldSystem, encounter->dto);
        UpdateGameRecords(fieldSystem, encounter->dto);
        (*state)++;
        break;

    case 4:
        FieldTransition_StartMap(task);
        (*state)++;
        break;

    case 5:
        MapObjectMan_UnpauseAllMovement(fieldSystem->mapObjMan);
        FieldTransition_FadeIn(task);
        (*state)++;
        break;

    case 6:
        FreeEncounter(encounter);

        if (FieldSystem_GetParkBallCount(fieldSystem) == 0) {
            ScriptManager_Change(task, 3, NULL);
            return FALSE;
        } else {
            return TRUE;
        }
    }

    return FALSE;
}

void Encounter_NewVsPalParkTransfer(FieldSystem *fieldSystem, FieldBattleDTO *dto)
{
    Encounter *encounter = NewEncounter(dto, EncEffects_CutInEffect(dto), EncEffects_BGM(dto), NULL);
    FieldSystem_CreateTask(fieldSystem, FieldTask_PalParkEncounter, encounter);
}

void Encounter_NewVsFirstBattle(FieldTask *task, int trainerID, enum HeapID heapID, int *resultMaskPtr)
{
    FieldSystem *fieldSystem = FieldTask_GetFieldSystem(task);
    FieldBattleDTO *dto = FieldBattleDTO_New(HEAP_ID_FIELD2, BATTLE_TYPE_TRAINER);
    FieldBattleDTO_Init(dto, fieldSystem);

    dto->battleStatusMask = BATTLE_STATUS_FIRST_BATTLE;
    dto->trainerIDs[BATTLER_ENEMY_1] = trainerID;
    dto->trainerIDs[BATTLER_ENEMY_2] = 0;
    dto->trainerIDs[BATTLER_PLAYER_2] = 0;

    Trainer_Encounter(dto, fieldSystem->saveData, heapID);
    GameRecords_IncrementRecordValue(SaveData_GetGameRecords(fieldSystem->saveData), RECORD_TRAINER_BATTLES_FOUGHT);
    StartEncounter(task, dto, EncEffects_CutInEffect(dto), EncEffects_BGM(dto), resultMaskPtr);
}

static BOOL FieldTask_CatchingTutorialEncounter(FieldTask *task)
{
    Encounter *encounter = FieldTask_GetEnv(task);
    FieldSystem *fieldSystem = FieldTask_GetFieldSystem(task);
    int *state = FieldTask_GetState(task);

    switch (*state) {
    case 0:
        MapObjectMan_PauseAllMovement(fieldSystem->mapObjMan);
        FieldTransition_StartEncounterEffect(task, encounter->introEffectID, encounter->battleBGM);
        (*state)++;
        break;

    case 1:
        FieldTransition_FinishMap(task);
        (*state)++;
        break;

    case 2:
        CallBattleTask(task, encounter->dto);
        (*state)++;
        break;

    case 3:
        (*state)++;
        break;

    case 4:
        FieldTransition_StartMap(task);
        (*state)++;
        break;

    case 5:
        MapObjectMan_UnpauseAllMovement(fieldSystem->mapObjMan);
        FieldTransition_FadeIn(task);
        (*state)++;
        break;

    case 6:
        FreeEncounter(encounter);
        return TRUE;
    }

    return FALSE;
}

void Encounter_NewCatchingTutorial(FieldTask *task)
{
    FieldSystem *fieldSystem = FieldTask_GetFieldSystem(task);
    FieldBattleDTO *dto = FieldBattleDTO_NewCatchingTutorial(HEAP_ID_FIELD2, fieldSystem);
    Encounter *encounter = NewEncounter(dto, EncEffects_CutInEffect(dto), EncEffects_BGM(dto), NULL);

    FieldTask_InitCall(task, FieldTask_CatchingTutorialEncounter, encounter);
}

void Encounter_NewVsTrainer(FieldTask *taskMan, int enemyTrainer1ID, int enemyTrainer2ID, int partnerTrainerID, enum HeapID heapID, int *resultMaskPtr)
{
    u32 battleType;
    FieldBattleDTO *dto;
    FieldSystem *fieldSystem = FieldTask_GetFieldSystem(taskMan);

    if (enemyTrainer2ID != 0 && enemyTrainer1ID != enemyTrainer2ID) {
        if (partnerTrainerID == 0) {
            battleType = BATTLE_TYPE_TAG_DOUBLES;
        } else {
            battleType = BATTLE_TYPE_TRAINER_WITH_AI_PARTNER;
        }
    } else if (enemyTrainer1ID == enemyTrainer2ID) {
        battleType = BATTLE_TYPE_TRAINER_DOUBLES;
    } else {
        battleType = BATTLE_TYPE_TRAINER;
    }

    RadarChain_Clear(fieldSystem->chain);
    dto = FieldBattleDTO_New(HEAP_ID_FIELD2, battleType);
    FieldBattleDTO_Init(dto, fieldSystem);

    if (fieldSystem->location->mapHeaderID >= MAP_HEADER_DISTORTION_WORLD_1F
        && fieldSystem->location->mapHeaderID <= MAP_HEADER_DISTORTION_WORLD_TURNBACK_CAVE_ROOM) {
        dto->battleStatusMask |= BATTLE_STATUS_DISTORTION;
    }

    dto->trainerIDs[BATTLER_ENEMY_1] = enemyTrainer1ID;
    dto->trainerIDs[BATTLER_ENEMY_2] = enemyTrainer2ID;
    dto->trainerIDs[BATTLER_PLAYER_2] = partnerTrainerID;

    Trainer_Encounter(dto, fieldSystem->saveData, heapID);
    GameRecords_IncrementRecordValue(SaveData_GetGameRecords(fieldSystem->saveData), RECORD_TRAINER_BATTLES_FOUGHT);
    StartEncounter(taskMan, dto, EncEffects_CutInEffect(dto), EncEffects_BGM(dto), resultMaskPtr);
}

void Encounter_NewVsLink(FieldTask *task, const u8 *partyOrder, int battleType)
{
    FieldSystem *fieldSystem = FieldTask_GetFieldSystem(task);
    Encounter *encounter;
    FieldBattleDTO *dto = FieldBattleDTO_New(HEAP_ID_FIELD2, battleType);
    FieldBattleDTO_InitWithPartyOrderFromSave(dto, fieldSystem, partyOrder);

    encounter = NewEncounter(dto, EncEffects_CutInEffect(dto), EncEffects_BGM(dto), NULL);
    FieldTask_InitCall(task, FieldTask_LinkEncounter, encounter);
}

static int sub_020516C8(const BattleRegulation *regulation, int battleType)
{
    int v0;
    int v1 = BattleRegulation_GetIndex(regulation);

    if (battleType & BATTLE_TYPE_2vs2) {
        v0 = (UnkEnum_0202F510_14);
    } else if (battleType & BATTLE_TYPE_DOUBLES) {
        v0 = (UnkEnum_0202F510_07);
    } else {
        v0 = (UnkEnum_0202F510_00);
    }

    if (v1 != 0xFF) {
        v0 += 1 + v1;
    }

    return v0;
}

void Encounter_NewVsWiFi(FieldTask *task, int param1, int normalizedLevel, int wifiBattleType)
{
    FieldSystem *fieldSystem = FieldTask_GetFieldSystem(task);
    Encounter *encounter;
    FieldBattleDTO *dto;
    int battleType, recordingResultCode, v5;

    if (wifiBattleType == 0) {
        battleType = BATTLE_TYPE_LINK | BATTLE_TYPE_TRAINER;
        dto = FieldBattleDTO_New(HEAP_ID_FIELD2, battleType);
        v5 = (UnkEnum_0202F510_00);
    } else if (wifiBattleType == 1) {
        battleType = BATTLE_TYPE_LINK_DOUBLES;
        dto = FieldBattleDTO_New(HEAP_ID_FIELD2, battleType);
        v5 = (UnkEnum_0202F510_07);
    } else {
        battleType = BATTLE_TYPE_FRONTIER_LINK | BATTLE_TYPE_TRAINER_DOUBLES | BATTLE_TYPE_2vs2;
        dto = FieldBattleDTO_New(HEAP_ID_FIELD2, battleType);
        dto->trainerIDs[BATTLER_ENEMY_1] = 1;
        dto->trainerIDs[BATTLER_ENEMY_2] = 2;

        Trainer_Encounter(dto, fieldSystem->saveData, HEAP_ID_FIELD2);

        v5 = (UnkEnum_0202F510_14);
    }

    FieldBattleDTO_InitWithNormalizedMonLevels(dto, fieldSystem, normalizedLevel);
    BattleRecording_New(fieldSystem->saveData, HEAP_ID_FIELD2, &recordingResultCode);
    dto->recordingType = v5;

    encounter = NewEncounter(dto, EncEffects_CutInEffect(dto), EncEffects_BGM(dto), NULL);
    encounter->unk_0C = param1;

    FieldTask_InitCall(task, FieldTask_WiFiEncounter, encounter);
}

static BOOL FieldTask_LinkEncounterWithRecording(FieldTask *task)
{
    FieldSystem *fieldSystem = FieldTask_GetFieldSystem(task);
    Encounter *encounter = FieldTask_GetEnv(task);
    int *state = FieldTask_GetState(task);

    switch (*state) {
    case 0:
        FieldTask_InitCall(task, FieldTask_LinkEncounter, encounter);
        (*state)++;
        break;

    case 1:
        if (BattleRecording_Exists() == 1) {
            BattleRecording_Free();
        }

        FieldCommManager_EnterBattleRoom(fieldSystem);
        return TRUE;
    }

    return FALSE;
}

void Encounter_NewVsLinkWithRecording(FieldSystem *fieldSystem, const u8 *partyOrder, int battleType)
{
    FieldBattleDTO *dto = FieldBattleDTO_New(HEAP_ID_FIELD2, battleType);
    FieldBattleDTO_InitWithPartyOrderFromSave(dto, fieldSystem, partyOrder);

    int recordingResultCode;
    BattleRecording_New(fieldSystem->saveData, HEAP_ID_FIELD2, &recordingResultCode);
    dto->recordingType = sub_020516C8(fieldSystem->battleRegulation, battleType);

    Encounter *encounter = NewEncounter(dto, EncEffects_CutInEffect(dto), EncEffects_BGM(dto), NULL);
    FieldSystem_CreateTask(fieldSystem, FieldTask_LinkEncounterWithRecording, encounter);
}

void Encounter_NewVsLinkWithRecordingAndParty(FieldSystem *fieldSystem, const Party *party, int battleType)
{
    FieldBattleDTO *dto = FieldBattleDTO_New(HEAP_ID_FIELD2, battleType);
    FieldBattleDTO_InitWithPartyOrder(dto, fieldSystem, party, NULL);

    int recordingResultCode;
    BattleRecording_New(fieldSystem->saveData, HEAP_ID_FIELD2, &recordingResultCode);
    dto->recordingType = sub_020516C8(fieldSystem->battleRegulation, battleType);

    Encounter *encounter = NewEncounter(dto, EncEffects_CutInEffect(dto), EncEffects_BGM(dto), NULL);
    FieldSystem_CreateTask(fieldSystem, FieldTask_LinkEncounterWithRecording, encounter);
}

static void UpdateGameRecords(FieldSystem *fieldSystem, FieldBattleDTO *dto)
{
    Pokemon *caughtMon;
    u32 battleType = dto->battleType;
    int resultMask = dto->resultMask;

    if (battleType & BATTLE_TYPE_LINK) {
        return;
    }

    if (battleType & BATTLE_TYPE_FRONTIER) {
        return;
    }

    if (battleType == BATTLE_TYPE_WILD_MON
        || battleType == BATTLE_TYPE_ROAMER
        || battleType == BATTLE_TYPE_AI_PARTNER) {
        if (resultMask == BATTLE_RESULT_WIN) {
            GameRecords_IncrementTrainerScore(SaveData_GetGameRecords(fieldSystem->saveData), TRAINER_SCORE_EVENT_WON_WILD_BATTLE);
        } else if (resultMask == BATTLE_RESULT_CAPTURED_MON) {
            // BUG: This always chooses slot 1 of a double-wild battle when the player has an AI partner,
            // rather than choosing the Pokemon that was actually captured.
            caughtMon = Party_GetPokemonBySlotIndex(dto->parties[BATTLER_ENEMY_1], 0);

            if (GetDexNumber(0, Pokemon_GetValue(caughtMon, MON_DATA_SPECIES, NULL))) {
                GameRecords_IncrementTrainerScore(SaveData_GetGameRecords(fieldSystem->saveData), TRAINER_SCORE_EVENT_CAPTURED_REGIONAL_MON);
            } else {
                GameRecords_IncrementTrainerScore(SaveData_GetGameRecords(fieldSystem->saveData), TRAINER_SCORE_EVENT_CAPTURED_NATIONAL_MON);
            }
        }
    } else if ((battleType & BATTLE_TYPE_TRAINER) || (battleType & BATTLE_TYPE_TAG)) {
        if (resultMask == BATTLE_RESULT_WIN) {
            GameRecords_IncrementTrainerScore(SaveData_GetGameRecords(fieldSystem->saveData), TRAINER_SCORE_EVENT_WON_TRAINER_BATTLE);
        }
    } else if ((battleType & BATTLE_TYPE_SAFARI) || (battleType & BATTLE_TYPE_PAL_PARK)) {
        if (resultMask == BATTLE_RESULT_CAPTURED_MON) {
            caughtMon = Party_GetPokemonBySlotIndex(dto->parties[BATTLER_ENEMY_1], 0);

            if (GetDexNumber(0, Pokemon_GetValue(caughtMon, MON_DATA_SPECIES, NULL))) {
                GameRecords_IncrementTrainerScore(SaveData_GetGameRecords(fieldSystem->saveData), TRAINER_SCORE_EVENT_CAPTURED_REGIONAL_MON);
            } else {
                GameRecords_IncrementTrainerScore(SaveData_GetGameRecords(fieldSystem->saveData), TRAINER_SCORE_EVENT_CAPTURED_NATIONAL_MON);
            }
        }
    }
}

static void UpdateJournal(FieldSystem *fieldSystem, FieldBattleDTO *dto)
{
    Pokemon *caughtMon;
    u32 battleType = dto->battleType;
    int resultMask = dto->resultMask;

    if (battleType & BATTLE_TYPE_LINK) {
        return;
    }

    if (battleType & BATTLE_TYPE_FRONTIER) {
        return;
    }

    if (battleType & BATTLE_TYPE_PAL_PARK) {
        return;
    }

    if (battleType == BATTLE_TYPE_WILD_MON
        || battleType == BATTLE_TYPE_ROAMER
        || battleType == BATTLE_TYPE_AI_PARTNER
        || battleType == BATTLE_TYPE_SAFARI) {
        JournalEntryMon *journalEntryMon;

        if (resultMask == BATTLE_RESULT_WIN) {
            fieldSystem->wildBattleMetadata.wildMonDefeated++;

            if (fieldSystem->wildBattleMetadata.wildMonDefeated >= 5) {
                caughtMon = Party_GetPokemonBySlotIndex(dto->parties[1], 0);
                journalEntryMon = JournalEntry_CreateEventMonDefeated(SaveData_GetPlayTime(fieldSystem->saveData), Pokemon_GetValue(caughtMon, MON_DATA_SPECIES, 0), Pokemon_GetValue(caughtMon, MON_DATA_GENDER, 0), dto->timeOfDay, HEAP_ID_FIELD2);
                JournalEntry_SaveData(fieldSystem->journalEntry, journalEntryMon, JOURNAL_MON);
            }
        } else if (resultMask == BATTLE_RESULT_CAPTURED_MON) {
            int caughtBattlerIdx = dto->caughtBattlerIdx;
            caughtMon = Party_GetPokemonBySlotIndex(dto->parties[caughtBattlerIdx], 0);
            journalEntryMon = JournalEntry_CreateEventMonCaught(SaveData_GetPlayTime(fieldSystem->saveData), Pokemon_GetValue(caughtMon, MON_DATA_SPECIES, 0), Pokemon_GetValue(caughtMon, MON_DATA_GENDER, 0), dto->timeOfDay, HEAP_ID_FIELD2);

            JournalEntry_SaveData(fieldSystem->journalEntry, journalEntryMon, JOURNAL_MON);
        }
    } else if ((battleType & BATTLE_TYPE_TRAINER) || (battleType & BATTLE_TYPE_TAG)) {
        if (resultMask == BATTLE_RESULT_WIN) {
            JournalEntry_CreateAndSaveEventTrainer(fieldSystem->journalEntry, fieldSystem->location->mapHeaderID, dto->trainerIDs[BATTLER_ENEMY_1], HEAP_ID_FIELD2);
        }
    }
}

void Encounter_NewVsGiratinaOrigin(FieldTask *task, u16 species, u8 level, int *resultMaskPtr, BOOL isLegendary)
{
    FieldBattleDTO *dto;
    FieldSystem *fieldSystem = FieldTask_GetFieldSystem(task);
    RadarChain_Clear(fieldSystem->chain);

    dto = FieldBattleDTO_New(HEAP_ID_FIELD2, BATTLE_TYPE_WILD_MON);
    FieldBattleDTO_Init(dto, fieldSystem);

    CreateWildMon_Scripted(fieldSystem, species, level, dto);

    Pokemon *wildMon = Party_GetPokemonBySlotIndex(dto->parties[BATTLER_ENEMY_1], 0);
    Pokemon_SetGiratinaOriginForm(wildMon);

    if (isLegendary) {
        dto->battleStatusMask |= BATTLE_STATUS_LEGENDARY;
    }

    dto->battleStatusMask |= BATTLE_STATUS_GIRATINA | BATTLE_STATUS_DISTORTION;
    dto->terrain = TERRAIN_GIRATINA;

    GameRecords_IncrementRecordValue(SaveData_GetGameRecords(fieldSystem->saveData), RECORD_WILD_BATTLES_FOUGHT);
    StartEncounter(task, dto, EncEffects_CutInEffect(dto), EncEffects_BGM(dto), resultMaskPtr);
}
