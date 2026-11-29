#ifndef POKEPLATINUM_VISIBLE_WILD_BATTLE_H
#define POKEPLATINUM_VISIBLE_WILD_BATTLE_H

#include "field/field_system_decl.h"
#include "field_battle_data_transfer.h"
#include "field_task.h"

// Headless on-map battle driver (Phase C Step 1). Lives in overlay5
// (resident) and drives the battle VM without starting the battle
// application and without the battle display. It is entered from
// FieldTask_WildEncounter State 2 for a visible wild, runs the battle
// headlessly on the map, and returns TRUE to State 3 when one turn has
// resolved (or the battle has ended). Vanilla battles are untouched: they
// still go through CallBattleTask and the battle application.

// How many distinct IO opcodes the empirical log can hold. There are 67
// BATTLE_COMMAND values (0-66); the log holds the set that actually fired,
// in first-seen order.
#define VISIBLE_WILD_BATTLE_OPCODE_LOG_MAX 72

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
    BOOL turnResolved; // the VM cycled back to command selection (turn 1 done)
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

// Pump the headless battle once per frame. Returns TRUE when the battle is
// done (one turn resolved, or the battle ended) and the teardown is
// complete; FALSE to keep running.
BOOL FieldTask_VisibleWildBattle(FieldTask *task);

#endif // POKEPLATINUM_VISIBLE_WILD_BATTLE_H
