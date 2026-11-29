#include "overlay005/visible_wild_battle.h"
#include "overlay005/visible_wild_hud.h"
#include "overlay005/visible_wild_menu.h"

#include <nitro.h>
#include <string.h>

#include "constants/battle.h"
#include "constants/battle/battle_controller.h"
#include "constants/charcode.h"
#include "constants/heap.h"
#include "constants/items.h"
#include "constants/moves.h"
#include "constants/pokemon.h"
#include "constants/string.h"

#include "generated/abilities.h"

#include "struct_defs/battle_system.h"
#include "struct_defs/battler_data.h"
#include "struct_defs/species.h"

#include "battle/battle_context.h"
#include "battle/battle_controller.h"
#include "battle/battle_controller_player.h"
#include "battle/battle_display.h"
#include "battle/battle_io_command.h"
#include "battle/battle_lib.h"
#include "battle/battle_system.h"
#include "battle/common.h"
#include "battle/message_defs.h"

#include "bag.h"
#include "bg_window.h"
#include "charcode_util.h"
#include "field/field_system.h"
#include "field_battle_data_transfer.h"
#include "field_message.h"
#include "field_task.h"
#include "flags.h"
#include "game_overlay.h"
#include "global/assert.h"
#include "global/pm_version.h"
#include "heap.h"
#include "item.h"
#include "math_util.h"
#include "message_util.h"
#include "overlay005/encounter_effect.h"
#include "party.h"
#include "pokedex.h"
#include "pokemon.h"
#include "string_gf.h"
#include "trainer_info.h"

FS_EXTERN_OVERLAY(battle);

// Phase C Step 6: frames to hold a feedback message on screen after it
// finishes printing, before advancing to the next message. 50 frames is
// ~0.83 seconds at 60 frames per second (timer-based auto-advance; holding
// A/B still speeds up the text printing itself via canSkipDelay = TRUE).
#define VISIBLE_WILD_FEEDBACK_BEAT_FRAMES 50

// Phase C Step 6: message text fragments for the win feedback, written as
// charcode_t arrays (CHAR_* constants) so they can be copied/appended with
// String_CopyChars / String_AppendChar without any tag-byte encoding.
// "Wild " + species + " fainted!" and species + " grew to Lv. " + level + "!".
static const charcode_t sVisibleWildFaintPrefix[] = {
    CHAR_W, CHAR_I, CHAR_L, CHAR_D, CHAR_SPACE, CHAR_EOS
};
static const charcode_t sVisibleWildFaintSuffix[] = {
    CHAR_SPACE, CHAR_F, CHAR_A, CHAR_I, CHAR_N, CHAR_T, CHAR_E, CHAR_D, CHAR_EXCLAMATION, CHAR_EOS
};
static const charcode_t sVisibleWildGrewToLv[] = {
    CHAR_SPACE, CHAR_G, CHAR_R, CHAR_E, CHAR_W, CHAR_SPACE, CHAR_T, CHAR_O, CHAR_SPACE, CHAR_L, CHAR_v, CHAR_PERIOD, CHAR_SPACE, CHAR_EOS
};
static const charcode_t sVisibleWildExclamation[] = {
    CHAR_EXCLAMATION, CHAR_EOS
};

// Phase C Step 6 feedback sub-states. The feedback runs after the battle
// ends (BattleContext_Main returned TRUE) and AwardExpAndEVs has run, and
// before Teardown. The flash runs first (it would wash out the message
// text if they overlapped), then the faint message, then one level-up
// message per leveled-up party mon, each held for a 50-frame beat.
enum VisibleWildFeedbackState {
    VISIBLE_WILD_FEEDBACK_FLASH,
    VISIBLE_WILD_FEEDBACK_FAINT_PRINT,
    VISIBLE_WILD_FEEDBACK_FAINT_BEAT,
    VISIBLE_WILD_FEEDBACK_LEVELUP_PRINT,
    VISIBLE_WILD_FEEDBACK_LEVELUP_BEAT,
    VISIBLE_WILD_FEEDBACK_DONE,
};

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
    BgConfig *bgConfig; // field's BgConfig (Phase C Step 6: FieldMessage window)
    int frames;
    int lastProgressFrame; // last frame the VM made any progress
    int prevCommand; // battleCtx->command on the last progress frame
    s32 prevPlayerHP; // battleMons[PLAYER_1].curHP on the last progress frame
    s32 prevWildHP; // battleMons[ENEMY_1].curHP on the last progress frame
    int commandSelectionsSeen; // times COMMAND_SELECTION_INPUT was reached
    s32 wildStartHP; // wild curHP when the turn was injected
    BOOL battleEnded; // Phase C Step 6: BattleContext_Main returned TRUE; the VM pump stops
    BOOL feedbackDone; // Phase C Step 6: feedback sequence complete; teardown can run
    int feedbackState; // Phase C Step 6: VISIBLE_WILD_FEEDBACK_* sub-state
    BOOL flashDone; // Phase C Step 6: EncounterEffect_Flash done flag
    Window feedbackWindow; // Phase C Step 6: FieldMessage window on BG_LAYER_MAIN_3
    u8 feedbackPrinter; // Phase C Step 6: printer ID from FieldMessage_Print
    int feedbackTimer; // Phase C Step 6: frames remaining in the 50-frame beat
    int feedbackLevelUpSlot; // Phase C Step 6: next party slot to check for a level-up message
    String *feedbackStr; // Phase C Step 6: current message string (freed after its beat)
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

// Phase C Step 6: append a NUL-terminated (CHAR_EOS) charcode_t array onto
// a String. There is no String_Append for a charcode_t array (String_Concat
// only takes a String *), so this loops over String_AppendChar.
static void VisibleWildBattle_AppendChars(String *dst, const charcode_t *chars)
{
    while (*chars != CHAR_EOS) {
        String_AppendChar(dst, *chars);
        chars++;
    }
}

// Phase C Step 6: build "Wild {species} fainted!" on HEAP_ID_FIELD1. The
// caller owns the returned String and must free it. The enemy is the wild
// single's lead (slot 0 of the enemy party, BATTLER_ENEMY_1).
static String *VisibleWildBattle_BuildFaintMessage(BattleSystem *battleSys)
{
    Pokemon *enemyMon = Party_GetPokemonBySlotIndex(BattleSystem_GetParty(battleSys, BATTLER_ENEMY_1), 0);
    u16 enemySpecies = Pokemon_GetValue(enemyMon, MON_DATA_SPECIES, NULL);
    String *speciesStr = MessageUtil_SpeciesName(enemySpecies, HEAP_ID_FIELD1);
    String *dst = String_Init(64, HEAP_ID_FIELD1);

    String_CopyChars(dst, sVisibleWildFaintPrefix);
    String_Concat(dst, speciesStr);
    VisibleWildBattle_AppendChars(dst, sVisibleWildFaintSuffix);
    String_Free(speciesStr);

    return dst;
}

// Phase C Step 6: build "{species} grew to Lv. {level}!" on HEAP_ID_FIELD1.
// The caller owns the returned String and must free it. The level is the
// mon's MON_DATA_LEVEL after AwardExpAndEVs (Step 5) bumped it.
static String *VisibleWildBattle_BuildLevelUpMessage(BattleSystem *battleSys, int slot)
{
    Pokemon *mon = Party_GetPokemonBySlotIndex(BattleSystem_GetParty(battleSys, BATTLER_US), slot);
    u16 species = Pokemon_GetValue(mon, MON_DATA_SPECIES, NULL);
    u32 newLevel = Pokemon_GetValue(mon, MON_DATA_LEVEL, NULL);
    String *speciesStr = MessageUtil_SpeciesName(species, HEAP_ID_FIELD1);
    String *lvlStr = String_Init(8, HEAP_ID_FIELD1);
    String *dst = String_Init(64, HEAP_ID_FIELD1);

    String_FormatInt(lvlStr, (int)newLevel, 3, PADDING_MODE_NONE, CHARSET_MODE_EN);
    String_Copy(dst, speciesStr);
    VisibleWildBattle_AppendChars(dst, sVisibleWildGrewToLv);
    String_Concat(dst, lvlStr);
    VisibleWildBattle_AppendChars(dst, sVisibleWildExclamation);
    String_Free(speciesStr);
    String_Free(lvlStr);

    return dst;
}

// Phase C Step 6: find the next party slot at or after `fromSlot` whose
// levelUpMons bit is set, or -1 if none. levelUpMons is the bitmask
// AwardExpAndEVs built in Finish (Step 5).
static int VisibleWildBattle_NextLevelUpSlot(BattleContext *battleCtx, int fromSlot)
{
    int slot;

    for (slot = fromSlot; slot < MAX_PARTY_SIZE; slot++) {
        if (battleCtx->levelUpMons & FlagIndex(slot)) {
            return slot;
        }
    }

    return -1;
}

// Phase C Step 6: start the win feedback (called once, when the battle ends
// on a WIN, after Finish has awarded Exp). Starts the white top-screen
// flash; the messages follow once the flash completes.
static void VisibleWildBattle_FeedbackStart(VisibleWildBattle *battle)
{
    battle->feedbackState = VISIBLE_WILD_FEEDBACK_FLASH;
    battle->flashDone = FALSE;
    battle->feedbackTimer = 0;
    battle->feedbackLevelUpSlot = 0;
    battle->feedbackStr = NULL;
    battle->feedbackDone = FALSE;

    // White flash on the top screen only (other screen unfaded). 16 is the
    // max white master-brightness level (Correction 1: NOT 0x1F, which is
    // out of the 0-16 brightness range; all vanilla callers use 16/-16).
    EncounterEffect_Flash(SCREEN_TOP, 16, 0, &battle->flashDone, 1);
}

// Phase C Step 6: pump the win feedback one frame. Returns TRUE when the
// feedback is complete (window cleared, teardown can run). The caller feeds
// the stall detector (lastProgressFrame = frames) every feedback frame.
static BOOL VisibleWildBattle_FeedbackUpdate(VisibleWildBattle *battle)
{
    BattleSystem *battleSys = battle->battleSys;
    BattleContext *battleCtx = battle->battleCtx;

    switch (battle->feedbackState) {
    case VISIBLE_WILD_FEEDBACK_FLASH:
        if (battle->flashDone) {
            // Flash done. Set up the message window on BG_LAYER_MAIN_3
            // (tile 2,19, 27x4, y=152..184, below the player HP bar) and
            // print the faint message. Do NOT call
            // FieldMessage_LoadTextPalettes: the field map already loaded
            // the text palette on MAIN_BG (fieldmap.c:205), and the HUD /
            // menu do not overwrite palette slot 13.
            FieldMessage_AddWindow(battle->bgConfig, &battle->feedbackWindow, BG_LAYER_MAIN_3);
            FieldMessage_DrawWindow(&battle->feedbackWindow, battleSys->options);
            battle->feedbackStr = VisibleWildBattle_BuildFaintMessage(battleSys);
            battle->feedbackPrinter = FieldMessage_Print(&battle->feedbackWindow, battle->feedbackStr, battleSys->options, TRUE);
            battle->feedbackState = VISIBLE_WILD_FEEDBACK_FAINT_PRINT;
        }
        break;

    case VISIBLE_WILD_FEEDBACK_FAINT_PRINT:
        if (FieldMessage_FinishedPrinting(battle->feedbackPrinter)) {
            battle->feedbackTimer = VISIBLE_WILD_FEEDBACK_BEAT_FRAMES;
            battle->feedbackState = VISIBLE_WILD_FEEDBACK_FAINT_BEAT;
        }
        break;

    case VISIBLE_WILD_FEEDBACK_FAINT_BEAT:
        if (--battle->feedbackTimer <= 0) {
            String_Free(battle->feedbackStr);
            battle->feedbackStr = NULL;
            battle->feedbackLevelUpSlot = VisibleWildBattle_NextLevelUpSlot(battleCtx, 0);

            if (battle->feedbackLevelUpSlot < 0) {
                battle->feedbackState = VISIBLE_WILD_FEEDBACK_DONE;
            } else {
                // Redraw the box (clears the faint text) and print the
                // first level-up message.
                FieldMessage_DrawWindow(&battle->feedbackWindow, battleSys->options);
                battle->feedbackStr = VisibleWildBattle_BuildLevelUpMessage(battleSys, battle->feedbackLevelUpSlot);
                battle->feedbackPrinter = FieldMessage_Print(&battle->feedbackWindow, battle->feedbackStr, battleSys->options, TRUE);
                battle->feedbackState = VISIBLE_WILD_FEEDBACK_LEVELUP_PRINT;
            }
        }
        break;

    case VISIBLE_WILD_FEEDBACK_LEVELUP_PRINT:
        if (FieldMessage_FinishedPrinting(battle->feedbackPrinter)) {
            battle->feedbackTimer = VISIBLE_WILD_FEEDBACK_BEAT_FRAMES;
            battle->feedbackState = VISIBLE_WILD_FEEDBACK_LEVELUP_BEAT;
        }
        break;

    case VISIBLE_WILD_FEEDBACK_LEVELUP_BEAT:
        if (--battle->feedbackTimer <= 0) {
            String_Free(battle->feedbackStr);
            battle->feedbackStr = NULL;
            battle->feedbackLevelUpSlot = VisibleWildBattle_NextLevelUpSlot(battleCtx, battle->feedbackLevelUpSlot + 1);

            if (battle->feedbackLevelUpSlot < 0) {
                battle->feedbackState = VISIBLE_WILD_FEEDBACK_DONE;
            } else {
                FieldMessage_DrawWindow(&battle->feedbackWindow, battleSys->options);
                battle->feedbackStr = VisibleWildBattle_BuildLevelUpMessage(battleSys, battle->feedbackLevelUpSlot);
                battle->feedbackPrinter = FieldMessage_Print(&battle->feedbackWindow, battle->feedbackStr, battleSys->options, TRUE);
                battle->feedbackState = VISIBLE_WILD_FEEDBACK_LEVELUP_PRINT;
            }
        }
        break;

    case VISIBLE_WILD_FEEDBACK_DONE:
        FieldMessage_ClearWindow(&battle->feedbackWindow);
        Window_Remove(&battle->feedbackWindow);
        battle->feedbackDone = TRUE;
        return TRUE;
    }

    return FALSE;
}

// Replicate Battle_FindEvolvingPartyMember (src/battle/battle_system.c:824-855).
// It is in the battle overlay, which the driver's Teardown unloads, so the
// logic is copied here verbatim. It is a consuming iterator over
// dto->leveledUpMonsMask: each call clears the next set bit and returns the
// evolution target species for that mon, or SPECIES_NONE when no more mons
// in the mask evolve. Only level-up evolutions are checked
// (EVO_CLASS_BY_LEVEL). The resultMask gate (WIN, CAPTURED_MON, or
// PLAYER_FLED) matches vanilla. Non-static so the post-battle evolution
// flow in encounter.c State 3 can call it after the battle overlay is gone.
u16 VisibleWild_FindEvolvingPartyMember(FieldBattleDTO *dto, int *outPartySlot, int *outEvoType)
{
    Pokemon *mon;
    u16 species = SPECIES_NONE;

    if (dto->resultMask != BATTLE_RESULT_WIN
        && dto->resultMask != BATTLE_RESULT_CAPTURED_MON
        && dto->resultMask != BATTLE_RESULT_PLAYER_FLED) {
        return SPECIES_NONE;
    }

    while (dto->leveledUpMonsMask) {
        for (*outPartySlot = 0; *outPartySlot < MAX_PARTY_SIZE; (*outPartySlot)++) {
            if (dto->leveledUpMonsMask & FlagIndex(*outPartySlot)) {
                dto->leveledUpMonsMask &= (FlagIndex(*outPartySlot) ^ 0xFFFFFFFF);
                break;
            }
        }

        if (*outPartySlot < MAX_PARTY_SIZE) {
            mon = Party_GetPokemonBySlotIndex(dto->parties[BATTLE_SIDE_PLAYER], *outPartySlot);
            species = Pokemon_GetEvolutionTargetSpecies(dto->parties[BATTLE_SIDE_PLAYER], mon, EVO_CLASS_BY_LEVEL, dto->mapEvolutionMethod, outEvoType);
            if (species) {
                return species;
            }
        }
    }

    return species;
}

// Replicate BattleSystem_RandNext (src/battle/battle_system.c:1308-1312).
// It is in the battle overlay and cannot be called from overlay5, so the
// LCRNG step is copied here verbatim. It advances battleSys->seedRandNext,
// the SAME seed the battle VM uses, so the RNG stream stays in sync. The
// driver's Setup sets seedRandNext = dto->seed, matching BattleSys_New.
static u16 VisibleWild_RandNext(BattleSystem *battleSys)
{
    battleSys->seedRandNext = battleSys->seedRandNext * LCRNG_MULTIPLIER + LCRNG_INCREMENT;
    return (u16)(battleSys->seedRandNext / LCRNG_DIVISOR);
}

// Replicate Battler_CanEscape (src/battle/battle_lib.c:3269-3308). It is in
// the battle overlay and cannot be called from overlay5, so the logic is
// copied here verbatim, with one deliberate omission: the failed-escape
// record increment (BattleController_EmitIncrementRecord) is skipped
// headlessly (record-keeping IO message, not battle logic). runAttempts is
// incremented ONLY on the speed path, matching vanilla.
// WHY the replication is necessary: the vanilla RUN action
// (BattleControllerPlayer_FleeCommand, battle_controller_player.c:1989-2025)
// loads subscript_escape or subscript_escape_failed, and BOTH print
// messages via PrintMessage -> BattleMessage_Print -> the NULL headless
// msgLoader, which would crash. The driver must decide the outcome itself.
static BOOL VisibleWild_CanEscape(BattleSystem *battleSys, BattleContext *battleCtx, int battler)
{
    u32 battleType = BattleSystem_GetBattleType(battleSys);
    int itemEffect = Battler_HeldItemEffect(battleCtx, battler);
    BOOL result = FALSE;

    if (itemEffect == HOLD_EFFECT_FLEE) {
        battleCtx->turnFlags[battler].fleeing = 1;
        result = TRUE;
    } else if (battleType & BATTLE_TYPE_NO_EXPERIENCE) {
        result = TRUE;
    } else if (Battler_Ability(battleCtx, battler) == ABILITY_RUN_AWAY) {
        battleCtx->turnFlags[battler].fleeing = 2;
        result = TRUE;
    } else {
        if (battleCtx->battleMons[battler].speed < battleCtx->battleMons[battler ^ 1].speed) {
            u8 escape = battleCtx->battleMons[battler].speed * 128 / battleCtx->battleMons[battler ^ 1].speed + battleCtx->runAttempts * 30;

            if (escape > VisibleWild_RandNext(battleSys) % 256) {
                result = TRUE;
            }
        } else {
            result = TRUE;
        }

        // Headless: skip BattleController_EmitIncrementRecord on failure
        // (record-keeping IO message, not battle logic).
        battleCtx->runAttempts++;
    }

    return result;
}

// Replicate BattleSystem_PokemonIsOT (src/battle/battle_lib.c:6286-6303).
// It is in the battle overlay and cannot be called from overlay5, so the
// logic is copied here verbatim. There is no ID getter on TrainerInfo; the
// OT check reads the ID, gender, and name from battleSys->trainerInfo.
static BOOL VisibleWild_PokemonIsOT(BattleSystem *battleSys, Pokemon *mon)
{
    TrainerInfo *trInfo = battleSys->trainerInfo[BATTLER_US];
    u32 trID = TrainerInfo_ID(trInfo);
    u32 trGender = TrainerInfo_Gender(trInfo);
    const charcode_t *trName = TrainerInfo_Name(trInfo);
    charcode_t monOTName[TRAINER_NAME_LEN + 1];

    Pokemon_GetValue(mon, MON_DATA_OT_NAME, monOTName);

    if (trID == Pokemon_GetValue(mon, MON_DATA_OT_ID, NULL)
        && trGender == Pokemon_GetValue(mon, MON_DATA_OT_GENDER, NULL)
        && CharCode_CompareNumChars(trName, monOTName, TRAINER_NAME_LEN) == 0) {
        return TRUE;
    }

    return FALSE;
}

// Replicate BattleScript_CalcEffortValues (src/battle/battle_script.c:10228-10330).
// It is static to the battle overlay and cannot be called from overlay5, so
// the logic is copied here verbatim. It is data-only (no display calls): it
// adds the defeated species' EV yields (plus Power item bonuses from
// ITEM_PARAM_EFFECT_PARAM, Pokerus x2, and Macho Brace x2) to the mon's EV
// fields, capped at MAX_EVS_ALL_STATS (510) total and MAX_EVS_SINGLE_STAT
// (255) per stat. The caller passes the defeated mon's species and form
// (from battleMons[faintedMon]).
static void VisibleWildBattle_CalcEffortValues(Party *party, int slot, int species, int form)
{
    // must declare C89-style to match
    int stat;
    s16 tmp = 0;
    u8 curEVs[STAT_MAX];
    u16 sumEVs;
    u16 item;
    int itemEffect;
    int itemPower;
    SpeciesData *personal = SpeciesData_FromMonForm(species, form, HEAP_ID_BATTLE);
    Pokemon *mon = Party_GetPokemonBySlotIndex(party, slot);
    item = Pokemon_GetValue(mon, MON_DATA_HELD_ITEM, NULL);
    itemEffect = Item_LoadParam(item, ITEM_PARAM_HOLD_EFFECT, HEAP_ID_BATTLE);
    itemPower = Item_LoadParam(item, ITEM_PARAM_EFFECT_PARAM, HEAP_ID_BATTLE);
    sumEVs = 0;

    for (stat = 0; stat < STAT_MAX; stat++) {
        curEVs[stat] = Pokemon_GetValue(mon, MON_DATA_HP_EV + stat, NULL);
        sumEVs += curEVs[stat];
    }

    for (stat = 0; stat < STAT_MAX; stat++) {
        if (sumEVs >= MAX_EVS_ALL_STATS) {
            break;
        }

        switch (stat) {
        case STAT_HP:
            tmp = SpeciesData_GetValue(personal, SPECIES_DATA_EV_HP_YIELD);
            if (itemEffect == HOLD_EFFECT_LVLUP_HP_EV_UP) {
                tmp += itemPower;
            }
            break;

        case STAT_ATTACK:
            tmp = SpeciesData_GetValue(personal, SPECIES_DATA_EV_ATK_YIELD);
            if (itemEffect == HOLD_EFFECT_LVLUP_ATK_EV_UP) {
                tmp += itemPower;
            }
            break;

        case STAT_DEFENSE:
            tmp = SpeciesData_GetValue(personal, SPECIES_DATA_EV_DEF_YIELD);
            if (itemEffect == HOLD_EFFECT_LVLUP_DEF_EV_UP) {
                tmp += itemPower;
            }
            break;

        case STAT_SPEED:
            tmp = SpeciesData_GetValue(personal, SPECIES_DATA_EV_SPEED_YIELD);
            if (itemEffect == HOLD_EFFECT_LVLUP_SPEED_EV_UP) {
                tmp += itemPower;
            }
            break;

        case STAT_SPECIAL_ATTACK:
            tmp = SpeciesData_GetValue(personal, SPECIES_DATA_EV_SP_ATK_YIELD);
            if (itemEffect == HOLD_EFFECT_LVLUP_SPATK_EV_UP) {
                tmp += itemPower;
            }
            break;

        case STAT_SPECIAL_DEFENSE:
            tmp = SpeciesData_GetValue(personal, SPECIES_DATA_EV_SP_DEF_YIELD);
            if (itemEffect == HOLD_EFFECT_LVLUP_SPDEF_EV_UP) {
                tmp += itemPower;
            }
            break;
        }

        if (Pokemon_HasPokerus(party, FlagIndex(slot))) {
            tmp *= 2;
        }

        if (itemEffect == HOLD_EFFECT_EVS_UP_SPEED_DOWN) {
            tmp *= 2;
        }

        // Don't let the sum of all EVs exceed the sum max
        if (sumEVs + tmp > MAX_EVS_ALL_STATS) {
            tmp -= sumEVs + tmp - MAX_EVS_ALL_STATS;
        }

        // Don't let the sum of EVs for this stat exceed the stat-local max
        if (curEVs[stat] + tmp > MAX_EVS_SINGLE_STAT) {
            tmp -= curEVs[stat] + tmp - MAX_EVS_SINGLE_STAT;
        }

        curEVs[stat] += tmp;
        sumEVs += tmp;
        Pokemon_SetValue(mon, MON_DATA_HP_EV + stat, &curEVs[stat]);
    }

    SpeciesData_Free(personal);
}

// Data-only Exp/EV/level-up award (Phase C Step 5). Replicates the data-only
// half of BattleScript_GetExpTask (SEQ_GET_EXP_START + the level-up and move
// learning states, battle_script.c:9685+), skipping all display/IO (the
// victory jingle, the "{0} gained {1} Exp. Points!" message, the gauge
// animation, the level-up summary, and the move-forget prompt). Runs in
// Finish, before the Party_Copy in Teardown, so the DTO gets the updated
// party. BtlCmd_CalcExpGain already ran headlessly during subscript_grant_exp
// and populated battleCtx->gainedExp / sharedExp; BattleContext_Init does
// NOT clear them, so they are still set here. No BattleSystem_ReloadPokemon
// is needed: the copy-back reads the Party, not battleMons (verified: the
// vanilla copy-back battle_main.c:680-790 has zero battleMons reads).
static void VisibleWildBattle_AwardExpAndEVs(BattleSystem *battleSys, BattleContext *battleCtx)
{
    Party *party = BattleSystem_GetParty(battleSys, BATTLER_US);
    int battler = (battleCtx->faintedMon >> 1) & 1; // side with the fainted mon (0 = player, in a wild single)
    int expBattler = 0; // side gaining Exp (player)
    int slot;

    for (slot = 0; slot < Party_GetCurrentCount(party); slot++) {
        Pokemon *mon = Party_GetPokemonBySlotIndex(party, slot);
        int item;
        int itemEffect;
        u32 totalExp = 0;

        if (Pokemon_GetValue(mon, MON_DATA_SPECIES, NULL) == 0
            || Pokemon_GetValue(mon, MON_DATA_HP, NULL) == 0
            || Pokemon_GetValue(mon, MON_DATA_LEVEL, NULL) == MAX_POKEMON_LEVEL) {
            continue;
        }

        item = Pokemon_GetValue(mon, MON_DATA_HELD_ITEM, NULL);
        itemEffect = Item_LoadParam(item, ITEM_PARAM_HOLD_EFFECT, HEAP_ID_BATTLE);

        if (battleCtx->sideGetExpMask[battler] & FlagIndex(slot)) {
            totalExp = battleCtx->gainedExp;
        }

        if (itemEffect == HOLD_EFFECT_EXP_SHARE) {
            totalExp += battleCtx->sharedExp;
        }

        if (itemEffect == HOLD_EFFECT_EXP_UP) {
            totalExp = totalExp * 150 / 100;
        }

        if (BattleSystem_GetBattleType(battleSys) & BATTLE_TYPE_TRAINER) {
            totalExp = totalExp * 150 / 100;
        }

        if (VisibleWild_PokemonIsOT(battleSys, mon) == FALSE) {
            if (Pokemon_GetValue(mon, MON_DATA_LANGUAGE, NULL) != gGameLanguage) {
                totalExp = totalExp * 170 / 100;
            } else {
                totalExp = totalExp * 150 / 100;
            }
        }

        // A mon that is neither a participant nor an Exp Share holder gains
        // nothing; vanilla's GetExpTask never visits it (its slot scan only
        // finds Exp Share holders and sideGetExpMask members). Skip it
        // entirely (no Exp, no EVs, no level-ups).
        if (totalExp == 0) {
            continue;
        }

        {
            u32 newExp = Pokemon_GetValue(mon, MON_DATA_EXPERIENCE, NULL) + totalExp;

            if (slot == battleCtx->selectedPartySlot[expBattler]) {
                battleCtx->battleMons[expBattler].exp = newExp;
            }

            Pokemon_SetValue(mon, MON_DATA_EXPERIENCE, &newExp);
        }

        VisibleWildBattle_CalcEffortValues(party, slot, battleCtx->battleMons[battleCtx->faintedMon].species, battleCtx->battleMons[battleCtx->faintedMon].formNum);

        // Level-up loop. Pokemon_ShouldLevelUp bumps MON_DATA_LEVEL each
        // time it returns TRUE, so this handles multi-level jumps from a
        // single KO. The levelUpMons flag is set once per level gained, as
        // in vanilla; Teardown's BattleContext_Get(BATTLECTX_LEVEL_UP_MONS)
        // records it in dto->leveledUpMonsMask.
        while (Pokemon_ShouldLevelUp(mon)) {
            int learnsetIndex = 0;
            u16 move;

            Pokemon_UpdateFriendship(mon, FRIENDSHIP_EVENT_LEVEL_UP, battleSys->mapHeader);
            Pokemon_CalcStats(mon);

            battleCtx->levelUpMons |= FlagIndex(slot);

            // Move learning: auto-learn if a slot is free, skip if full.
            // A move-forget prompt is Step 6/polish.
            while (TRUE) {
                u16 result = Pokemon_LevelUpMove(mon, &learnsetIndex, &move);

                if (result == LEARNSET_NO_MOVE_TO_LEARN) {
                    break;
                } else if (result == LEARNSET_MOVE_ALREADY_KNOWN) {
                    continue;
                } else if (result == LEARNSET_ALL_SLOTS_FILLED) {
                    // Skip: do not overwrite existing moves silently.
                    break;
                } else {
                    // Default: the move was written into an open slot by
                    // Pokemon_AddMove. Continue in case multiple moves are
                    // learned at this level.
                    continue;
                }
            }
        }

        // Vanilla GetExpTask clears this mon's sideGetExpMask flag when done.
        battleCtx->sideGetExpMask[battler] &= (FlagIndex(slot) ^ 0xFFFFFFFF);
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

    // Phase C Step 5: award Exp/EVs/level-ups on a win, before Teardown's
    // Party_Copy. (The Exp gauge and level-up summary are Step 6.)
    if ((battle->battleSys->resultMask & ~0xC0) == BATTLE_RESULT_WIN) {
        VisibleWildBattle_AwardExpAndEVs(battle->battleSys, battle->battleCtx);
    }
}

// Wild move AI (Phase C Step 5, option (a)): random valid PP move. This is a
// v1 SIMPLIFICATION, not a vanilla match: vanilla wilds use the full
// TrainerAI_Main scoring (trainer_ai.c:258), which lives in the trainer_ai
// overlay and cannot be loaded while the map is up. Wilds carry no AI-flags
// field. Injects the wild's battlerActions for this turn (FIGHT + the
// chosen move, or Struggle if no move has PP).
static void VisibleWildBattle_InjectWildMove(BattleSystem *battleSys, BattleContext *battleCtx)
{
    int validSlots[LEARNED_MOVES_MAX];
    int validCount = 0;
    int slot;

    for (slot = 0; slot < LEARNED_MOVES_MAX; slot++) {
        if (battleCtx->battleMons[BATTLER_ENEMY_1].moves[slot] != MOVE_NONE
            && battleCtx->battleMons[BATTLER_ENEMY_1].ppCur[slot] > 0) {
            validSlots[validCount++] = slot;
        }
    }

    if (validCount == 0) {
        // 0 PP on every move: Struggle. Set the struggling flag AND inject
        // FIGHT; the move is resolved via moveTemp = MOVE_STRUGGLE
        // (battle_controller_player.c:1866-1867).
        battleCtx->turnFlags[BATTLER_ENEMY_1].struggling = TRUE;
        battleCtx->moveSlot[BATTLER_ENEMY_1] = 0;
        battleCtx->moveSelected[BATTLER_ENEMY_1] = MOVE_STRUGGLE;
    } else {
        int chosen = validSlots[VisibleWild_RandNext(battleSys) % validCount];

        battleCtx->moveSlot[BATTLER_ENEMY_1] = chosen;
        battleCtx->moveSelected[BATTLER_ENEMY_1] = battleCtx->battleMons[BATTLER_ENEMY_1].moves[chosen];
    }

    battleCtx->battlerActions[BATTLER_ENEMY_1][BATTLE_ACTION_SELECTED_COMMAND] = PLAYER_INPUT_FIGHT;
    battleCtx->battlerActions[BATTLER_ENEMY_1][BATTLE_ACTION_PICK_COMMAND] = BATTLE_CONTROL_FIGHT;
    battleCtx->battlerActions[BATTLER_ENEMY_1][BATTLE_ACTION_CHOOSE_TARGET] = BATTLER_PLAYER_1;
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

    // Phase C Step 6: keep the field's BgConfig for the FieldMessage window
    // (the feedback runs on BG_LAYER_MAIN_3 of the field's BgConfig).
    battle->bgConfig = bgConfig;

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

    // Phase C Step 6: while the battle has ended and the win feedback is
    // running, skip the VM pump (sections 1-5 below) and run only the
    // feedback. BattleContext_Main already returned TRUE and must not be
    // called again. The HUD stays up (the message window sits below it)
    // and the stall detector is fed every feedback frame, so the 600-frame
    // stall never fires while the flash / messages are showing.
    if (battle->battleEnded) {
        if (!battle->feedbackDone) {
            battle->feedbackDone = VisibleWildBattle_FeedbackUpdate(battle);
            battle->lastProgressFrame = battle->frames;
            VisibleWildHud_Update(battle->hud);
        }

        if (battle->feedbackDone) {
            VisibleWildBattle_Teardown(battle);
            Heap_Free(battle);
            return TRUE;
        }

        return FALSE;
    }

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
    // of the Step 1/2 auto-injection; the wild battler (i = 1) gets the
    // Step 5 random-AI injection. While the menu is waiting, the battle
    // stays paused at COMMAND_SELECTION_INPUT and BattleContext_Main is NOT
    // called (the vanilla command-selection handler would run and read the
    // nonexistent battle subscreen). The stall detector is fed every
    // waiting frame so it never fires while the player is choosing.
    if (battleCtx->command == BATTLE_CONTROL_COMMAND_SELECTION_INPUT) {
        VisibleWildMenuResult menuResult = VisibleWildMenu_Update(battle->menu);

        // Waiting on the player is not a stall.
        battle->lastProgressFrame = battle->frames;

        if (menuResult == VISIBLE_WILD_MENU_WAITING) {
            skipVM = TRUE;
        } else if (menuResult == VISIBLE_WILD_MENU_RUN) {
            // RUN (Phase C Step 5): decide the outcome here, with the
            // replicated escape check. The vanilla RUN action loads
            // subscript_escape / subscript_escape_failed, and BOTH print
            // messages via the NULL headless msgLoader, so the driver must
            // NOT let the VM run it.
            if (VisibleWild_CanEscape(battleSys, battleCtx, BATTLER_PLAYER_1)) {
                // Escaped: set resultMask = PLAYER_FLED | TRY_FLEE (0x85)
                // and advance to RESULT directly. BattleContext_Main would
                // force RESULT anyway (resultMask != 0, TRY_FLEE_WAIT clear),
                // but setting it directly is cleaner. HandleResult's TRY_FLEE
                // branch ends the fight. (0x85 & 0x3F = 0x05 = PLAYER_FLED
                // after the teardown's copy-back mask.)
                battleSys->resultMask = VISIBLE_WILD_FLEE_RESULT_MASK;
                battleCtx->command = BATTLE_CONTROL_RESULT;
            } else {
                // Failed escape: the player's turn is consumed (MOVE_END is
                // vanilla's own "done" marker), and the wild attacks. Set
                // attacker/defender so MoveEnd's RecoverStatusByAbility
                // checks see the right mon (in vanilla FleeCommand sets
                // attacker = the runner).
                battleCtx->battlerActions[BATTLER_PLAYER_1][BATTLE_ACTION_SELECTED_COMMAND] = PLAYER_INPUT_RUN;
                battleCtx->battlerActions[BATTLER_PLAYER_1][BATTLE_ACTION_PICK_COMMAND] = BATTLE_CONTROL_MOVE_END;
                battleCtx->attacker = BATTLER_PLAYER_1;
                battleCtx->defender = BATTLER_ENEMY_1;

                // Wild battler (i = 1): random valid PP move (Step 5 AI).
                VisibleWildBattle_InjectWildMove(battleSys, battleCtx);

                // Record the wild's HP at the first injection only, so the
                // log's wildHPDecreased compares the end HP against the
                // battle-start HP instead of the HP at the last turn's
                // injection.
                if (battle->commandSelectionsSeen == 0) {
                    battle->wildStartHP = battleCtx->battleMons[BATTLER_ENEMY_1].curHP;
                }

                battle->commandSelectionsSeen++;
                battleCtx->command = BATTLE_CONTROL_CALC_TURN_ORDER;
            }
        } else {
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

            // Wild battler (i = 1): random valid PP move (Step 5 AI).
            VisibleWildBattle_InjectWildMove(battleSys, battleCtx);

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
    // Phase C Step 6: record the proof outcome and award Exp (Finish),
    // then run the win feedback (flash + messages) before Teardown. The
    // feedback runs over the following frames (the top-of-function block
    // above pumps it); this frame just starts it. Non-win results skip
    // the feedback and tear down on the next frame via the same block.
    if (finished) {
        battle->battleEnded = TRUE;
        VisibleWildBattle_Finish(battle, battle->commandSelectionsSeen >= 1, TRUE);

        if ((battleSys->resultMask & ~0xC0) == BATTLE_RESULT_WIN) {
            VisibleWildBattle_FeedbackStart(battle);
        } else {
            battle->feedbackDone = TRUE;
        }

        return FALSE;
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
