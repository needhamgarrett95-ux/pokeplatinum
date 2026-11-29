#ifndef POKEPLATINUM_VISIBLE_WILD_BATTLE_H
#define POKEPLATINUM_VISIBLE_WILD_BATTLE_H

#include "field/field_system_decl.h"
#include "field_battle_data_transfer.h"
#include "field_task.h"

// Headless on-map battle driver (Phase C Step 1 + Step 2). Lives in overlay5
// (resident) and drives the battle VM without starting the battle
// application and without the battle display. It is entered from
// FieldTask_WildEncounter State 2 for a visible wild, runs the battle
// headlessly on the map, and returns TRUE to State 3 when the battle has
// ended (BattleContext_Main returned TRUE at BATTLE_CONTROL_END_WAIT).
// Vanilla battles are untouched: they still go through CallBattleTask and
// the battle application.

// How many distinct IO opcodes the empirical log can hold. There are 67
// BATTLE_COMMAND values (0-66); the log holds the set that actually fired,
// in first-seen order.
#define VISIBLE_WILD_BATTLE_OPCODE_LOG_MAX 72

// Headless player-flee result mask (Phase C Step 2, for Step 4). When the
// player flees, the driver sets battleSys->resultMask to this value.
// PLAYER_FLED | TRY_FLEE = 0x05 | 0x80 = 0x85. TRY_FLEE_WAIT (0x40) is left
// clear so BattleContext_Main forces BATTLE_CONTROL_RESULT immediately, and
// HandleResult takes the TRY_FLEE branch straight to BATTLE_CONTROL_FIGHT_END.
// The teardown copy-back masks out 0xC0, so dto->resultMask becomes
// PLAYER_FLED (0x85 & 0x3F = 0x05). Do NOT use WIN | TRY_FLEE (0x81): that
// masks to WIN (0x01), which would falsely report a win and leave a Poké
// Radar chain intact. Not wired to any flee path in Step 2 (the driver only
// injects FIGHT; the Run menu is Step 4).
#define VISIBLE_WILD_FLEE_RESULT_MASK (BATTLE_RESULT_PLAYER_FLED | BATTLE_RESULT_TRY_FLEE)

// Frames without any VM progress (no command change, no IO opcode, no HP
// change) before the driver declares a stall and fails loudly. 600 frames
// is 10 seconds at 60 frames per second.
#define VISIBLE_WILD_BATTLE_STALL_FRAMES 600

// Empirical record of the last headless battle, kept in overlay5 BSS so it
// survives the battle and can be read after the fact. This is how the
// opcode whitelist for later steps is built: the log lists every
// BATTLE_COMMAND value the VM actually emitted during the proof, in
// first-seen order.
typedef struct VisibleWildBattleLog {
    u8 opcodes[VISIBLE_WILD_BATTLE_OPCODE_LOG_MAX];
    u8 opcodeCount; // distinct opcodes logged, in first-seen order
    u16 opcodeEvents; // total data[0] events seen, including repeats
    u8 firstUnknownOpcode; // first out-of-range opcode seen, 0 if none
    s32 wildStartHP; // wild curHP when the turn was injected
    s32 wildEndHP; // wild curHP when the driver finished
    BOOL wildHPDecreased; // wildEndHP < wildStartHP (damage was dealt)
    BOOL turnResolved; // at least one turn was injected before the battle ended
    BOOL finished; // BattleContext_Main returned TRUE (battle ended)
    int stallCommand; // battleCtx->command when a stall was declared, -1 if none
    u8 stallData0[2]; // battlers[0..1]->data[0] when a stall was declared
    int frames; // frames the driver ran
} VisibleWildBattleLog;

// The log for the last headless battle. Read it after a battle to get the
// empirical opcode list and the proof outcome.
const VisibleWildBattleLog *VisibleWildBattle_GetLog(void);

// Set up the headless battle (load the battle overlay, create the battle
// heap, replicate BattleSys_New for a wild single) and start the pump task
// as a child of the given task. The parent suspends until the pump task
// returns TRUE. fieldSystem is accepted for the call-site convention; all
// battle inputs come from the DTO.
void FieldTask_StartVisibleWildBattle(FieldTask *task, FieldSystem *fieldSystem, FieldBattleDTO *dto);

// Pump the headless battle once per frame. Returns TRUE when the battle has
// ended (BattleContext_Main returned TRUE at BATTLE_CONTROL_END_WAIT) and the
// teardown is complete; FALSE to keep running.
BOOL FieldTask_VisibleWildBattle(FieldTask *task);

// Replicate Battle_FindEvolvingPartyMember (battle overlay, unloaded by the
// driver's Teardown). Consuming iterator over dto->leveledUpMonsMask: each
// call clears the next set bit and returns the evolution target species for
// that mon, or SPECIES_NONE when no more mons in the mask evolve. Only
// level-up evolutions are checked (EVO_CLASS_BY_LEVEL). Called by the
// post-battle evolution flow in encounter.c State 3.
u16 VisibleWild_FindEvolvingPartyMember(FieldBattleDTO *dto, int *outPartySlot, int *outEvoType);

#endif // POKEPLATINUM_VISIBLE_WILD_BATTLE_H
