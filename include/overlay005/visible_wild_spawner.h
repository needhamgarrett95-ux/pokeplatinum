#ifndef POKEPLATINUM_VISIBLE_WILD_SPAWNER_H
#define POKEPLATINUM_VISIBLE_WILD_SPAWNER_H

#include "constants/map_object.h"

#include "struct_decls/map_object.h"

#include "field/field_system_decl.h"
#include "field_task.h"
#include "overworld_anim_manager.h"
#include "sys_task.h"

// Visible wild Pokemon on Route 201 (Phase A). One spawner exists per map
// entry, owned by the FieldSystem, and only on Route 201. Wilds are ambient:
// they despawn before saving and are respawned fresh on map entry.

#define VISIBLE_WILD_MAX_COUNT     6
#define VISIBLE_WILD_INITIAL_COUNT 4

// Frames of lifetime for a wild: 20 to 45 seconds at 60 frames per second.
#define VISIBLE_WILD_MIN_LIFETIME_FRAMES 1200
#define VISIBLE_WILD_MAX_LIFETIME_FRAMES 2700

// One spawn attempt per second while under the cap.
#define VISIBLE_WILD_SPAWN_COOLDOWN_FRAMES 60

// Wilds spawn in a ring this far from the player, in tiles.
#define VISIBLE_WILD_SPAWN_MIN_DIST 5
#define VISIBLE_WILD_SPAWN_MAX_DIST 7

// A wild further than this from the player is culled, in tiles.
#define VISIBLE_WILD_MAX_DIST_FROM_PLAYER 10

// Distinct localIDs for wilds, so they never collide with the localID 0
// reuse path in MapObjectMan_AddMapObjectFromHeader.
#define VISIBLE_WILD_FIRST_LOCAL_ID 200

// LocalID for the stepped-out lead Pokemon (Phase B). Wilds use 200-205,
// so 210 is the next free slot in that reserved range.
#define VISIBLE_WILD_LEAD_LOCAL_ID 210

// Frames of the beat in the intro task between the lead stepping out and
// the battle handoff (Phase B).
#define VISIBLE_WILD_INTRO_BEAT_FRAMES 30

typedef struct VisibleWild {
    BOOL active;
    BOOL triggered;
    u16 species;
    u8 level;
    BOOL isShiny;
    u32 personality; // shiny personality from Pokemon_FindShinyPersonality, 0 if not shiny
    s16 x;
    s16 z;
    u16 localID;
    u16 lifetimeFrames; // frames remaining; 60 frames = 1 second
    MapObject *mapObj; // NULL when inactive; invalid after MapObject_Delete
} VisibleWild;

typedef struct VisibleWildSpawner {
    FieldSystem *fieldSystem;
    SysTask *task;
    VisibleWild wilds[VISIBLE_WILD_MAX_COUNT];
    u16 liveCount;
    u16 spawnCooldownFrames;
    BOOL suspended; // TRUE from trigger until the post-battle hook resumes the tick
    BOOL battleActive; // TRUE while a visible-wild battle (intro + battle) is in progress
    int foughtWildIndex; // index into wilds[] of the wild being fought, -1 when none
    MapObject *leadMapObj; // the stepped-out lead, NULL when none is out
} VisibleWildSpawner;

typedef struct VisibleWildIntro {
    VisibleWildSpawner *spawner;
    int wildIndex;
    MapObject *leadMapObj; // NULL until spawned, NULL if no lead
    OverworldAnimManager *exclaimAnim; // NULL until started
    int delayFrames; // beat counter
    BOOL leadStepStarted;
    int leadStepDir; // side tile the lead steps to (DIR_*), DIR_NONE if no lead
    int dirToWild; // direction from the player to the wild, DIR_NONE until set
} VisibleWildIntro;

BOOL FieldTask_VisibleWildIntro(FieldTask *task);

VisibleWildSpawner *VisibleWildSpawner_New(FieldSystem *fieldSystem);
void VisibleWildSpawner_Delete(VisibleWildSpawner *spawner);
void VisibleWildSpawner_Task(SysTask *task, void *param);
BOOL VisibleWildSpawner_TrySpawn(VisibleWildSpawner *spawner);
void VisibleWildSpawner_Despawn(VisibleWildSpawner *spawner, int index);
void VisibleWildSpawner_DespawnAll(VisibleWildSpawner *spawner);
BOOL VisibleWildSpawner_RollWild(VisibleWildSpawner *spawner, u16 *species, u8 *level, BOOL *isShiny, u32 *personality);
VisibleWild *VisibleWildSpawner_GetWildAt(VisibleWildSpawner *spawner, int x, int z);
VisibleWild *VisibleWildSpawner_GetWildByMapObject(VisibleWildSpawner *spawner, const MapObject *mapObj);
VisibleWild *VisibleWildSpawner_GetFacingWild(VisibleWildSpawner *spawner);
BOOL VisibleWildSpawner_IsActive(FieldSystem *fieldSystem);
BOOL VisibleWildSpawner_CheckTrigger(VisibleWildSpawner *spawner);
void VisibleWildSpawner_OnWildTriggered(VisibleWildSpawner *spawner, VisibleWild *wild);
void VisibleWildSpawner_TriggerWildByMapObject(VisibleWildSpawner *spawner, const MapObject *mapObj);
MapObject *VisibleWildSpawner_SpawnLead(VisibleWildSpawner *spawner, VisibleWild *wild, u16 leadSpecies, int *stepDirOut);
void VisibleWildSpawner_OnBattleEnded(VisibleWildSpawner *spawner, int resultMask);

#endif // POKEPLATINUM_VISIBLE_WILD_SPAWNER_H
