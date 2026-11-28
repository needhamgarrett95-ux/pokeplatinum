#include "overlay005/visible_wild_spawner.h"

#include <nitro.h>
#include <string.h>

#include "constants/battle.h"
#include "constants/heap.h"
#include "constants/fieldmap.h"
#include "constants/map_object.h"
#include "constants/species.h"
#include "generated/movement_types.h"
#include "generated/object_events_gfx.h"

#include "struct_defs/events.h"

#include "field/field_system.h"

#include "overlay005/ov5_021F5A10.h"
#include "overlay006/wild_encounters.h"

#include "encounter.h"
#include "field_battle_data_transfer.h"
#include "field_task.h"
#include "heap.h"
#include "inlines.h"
#include "map_header.h"
#include "map_header_data.h"
#include "map_object.h"
#include "map_object_move.h"
#include "map_tile_behavior.h"
#include "math_util.h"
#include "overworld_anim_manager.h"
#include "party.h"
#include "player_avatar.h"
#include "pokemon.h"
#include "pokeradar.h"
#include "sound_playback.h"
#include "sys_task.h"
#include "system.h"
#include "terrain_collision_manager.h"
#include "unk_02054884.h"
#include "unk_020655F4.h"

#define VISIBLE_WILD_SPAWN_TRIES 12

typedef struct VisibleWildSpeciesGraphics {
    u16 species;
    u16 graphicsID;
} VisibleWildSpeciesGraphics;

// Species to overworld graphics ID. Kept as data so later routes add rows.
// A species with no row here (for example a swarm Doduo on Route 201, which
// has no overworld sprite) simply never spawns as a visible wild.
static const VisibleWildSpeciesGraphics sVisibleWildSpeciesGraphics[] = {
    { SPECIES_STARLY, OBJ_EVENT_GFX_STARLY },
    { SPECIES_BIDOOF, OBJ_EVENT_GFX_BIDOOF },
    { SPECIES_SHINX, OBJ_EVENT_GFX_SHINX },
    { SPECIES_KRICKETOT, OBJ_EVENT_GFX_KRICKETOT },
};

// Species to overworld graphics ID for the stepped-out lead (Phase B
// Step 4). All nine starter-line species and the four Route 201 wild
// species have complete rows in object_event_gfx_data.c, so no new art is
// needed. A lead species with no row here spawns no lead.
static const VisibleWildSpeciesGraphics sVisibleWildLeadSpeciesGraphics[] = {
    { SPECIES_TURTWIG, OBJ_EVENT_GFX_TURTWIG },
    { SPECIES_GROTLE, OBJ_EVENT_GFX_GROTLE },
    { SPECIES_TORTERRA, OBJ_EVENT_GFX_TORTERRA },
    { SPECIES_CHIMCHAR, OBJ_EVENT_GFX_CHIMCHAR },
    { SPECIES_MONFERNO, OBJ_EVENT_GFX_MONFERNO },
    { SPECIES_INFERNAPE, OBJ_EVENT_GFX_INFERNAPE },
    { SPECIES_PIPLUP, OBJ_EVENT_GFX_PIPLUP },
    { SPECIES_PRINPLUP, OBJ_EVENT_GFX_PRINPLUP },
    { SPECIES_EMPOLEON, OBJ_EVENT_GFX_EMPOLEON },
    { SPECIES_STARLY, OBJ_EVENT_GFX_STARLY },
    { SPECIES_BIDOOF, OBJ_EVENT_GFX_BIDOOF },
    { SPECIES_SHINX, OBJ_EVENT_GFX_SHINX },
    { SPECIES_KRICKETOT, OBJ_EVENT_GFX_KRICKETOT },
};

static BOOL VisibleWildSpawner_IsTileValidForSpawn(VisibleWildSpawner *spawner, int x, int z);
static int VisibleWildSpawner_GraphicsIDForSpecies(u16 species);
static int VisibleWildSpawner_LeadGraphicsIDForSpecies(u16 species);
static int VisibleWildSpawner_ChebyshevDistance(int x1, int z1, int x2, int z2);
static int VisibleWildSpawner_DirFromPlayerToWild(FieldSystem *fieldSystem, VisibleWild *wild);
static int VisibleWildSpawner_OppositeDir(int dir);
static int VisibleWildSpawner_RotateCounterClockwise(int dir);
static int VisibleWildSpawner_RotateClockwise(int dir);

VisibleWildSpawner *VisibleWildSpawner_New(FieldSystem *fieldSystem)
{
    VisibleWildSpawner *spawner = Heap_Alloc(HEAP_ID_FIELD2, sizeof(VisibleWildSpawner));

    if (spawner == NULL) {
        return NULL;
    }

    memset(spawner, 0, sizeof(VisibleWildSpawner));
    spawner->fieldSystem = fieldSystem;
    spawner->foughtWildIndex = -1;
    spawner->task = SysTask_Start(VisibleWildSpawner_Task, spawner, 5);

    if (spawner->task == NULL) {
        Heap_Free(spawner);
        return NULL;
    }

    for (int i = 0; i < VISIBLE_WILD_INITIAL_COUNT; i++) {
        VisibleWildSpawner_TrySpawn(spawner);
    }

    return spawner;
}

void VisibleWildSpawner_Delete(VisibleWildSpawner *spawner)
{
    if (spawner == NULL) {
        return;
    }

    VisibleWildSpawner_DespawnAll(spawner);

    // The lead dies with the spawner even if a path deletes the spawner
    // without deleting all map objects first.
    if (spawner->leadMapObj != NULL) {
        MapObject_Delete(spawner->leadMapObj);
        spawner->leadMapObj = NULL;
    }

    if (spawner->task != NULL) {
        SysTask_Done(spawner->task);
        spawner->task = NULL;
    }

    Heap_Free(spawner);
}

void VisibleWildSpawner_Task(SysTask *task, void *param)
{
    VisibleWildSpawner *spawner = param;
    FieldSystem *fieldSystem = spawner->fieldSystem;

    // Suspended while a visible-wild battle (intro + battle) is in progress:
    // no lifetimes tick down, no new wilds spawn, and no second trigger can
    // fire. Cleared only by VisibleWildSpawner_OnBattleEnded.
    if (spawner->suspended) {
        return;
    }

    if (fieldSystem == NULL || fieldSystem->playerAvatar == NULL) {
        return;
    }

    if (fieldSystem->location->mapHeaderID != MAP_HEADER_ROUTE_201) {
        return;
    }

    int playerX = PlayerAvatar_GetXPos(fieldSystem->playerAvatar);
    int playerZ = PlayerAvatar_GetZPos(fieldSystem->playerAvatar);

    for (int i = 0; i < VISIBLE_WILD_MAX_COUNT; i++) {
        VisibleWild *wild = &spawner->wilds[i];

        if (!wild->active || wild->mapObj == NULL) {
            continue;
        }

        // Track the wild's current tile; it wanders away from its spawn tile.
        wild->x = MapObject_GetX(wild->mapObj);
        wild->z = MapObject_GetZ(wild->mapObj);

        if (wild->lifetimeFrames > 0) {
            wild->lifetimeFrames--;
        }

        if (wild->lifetimeFrames == 0
            || VisibleWildSpawner_ChebyshevDistance(wild->x, wild->z, playerX, playerZ) > VISIBLE_WILD_MAX_DIST_FROM_PLAYER) {
            VisibleWildSpawner_Despawn(spawner, i);
        }
    }

    if (spawner->spawnCooldownFrames > 0) {
        spawner->spawnCooldownFrames--;
    } else if (spawner->liveCount < VISIBLE_WILD_MAX_COUNT) {
        VisibleWildSpawner_TrySpawn(spawner);
        spawner->spawnCooldownFrames = VISIBLE_WILD_SPAWN_COOLDOWN_FRAMES;
    }

    VisibleWildSpawner_CheckTrigger(spawner);
}

BOOL VisibleWildSpawner_TrySpawn(VisibleWildSpawner *spawner)
{
    FieldSystem *fieldSystem = spawner->fieldSystem;
    int index = -1;

    for (int i = 0; i < VISIBLE_WILD_MAX_COUNT; i++) {
        if (!spawner->wilds[i].active) {
            index = i;
            break;
        }
    }

    if (index == -1) {
        return FALSE;
    }

    u16 species;
    u8 level;
    BOOL isShiny;
    u32 personality;

    if (!VisibleWildSpawner_RollWild(spawner, &species, &level, &isShiny, &personality)) {
        return FALSE;
    }

    int graphicsID = VisibleWildSpawner_GraphicsIDForSpecies(species);

    if (graphicsID == -1) {
        return FALSE;
    }

    int playerX = PlayerAvatar_GetXPos(fieldSystem->playerAvatar);
    int playerZ = PlayerAvatar_GetZPos(fieldSystem->playerAvatar);
    int x = playerX;
    int z = playerZ;
    BOOL foundTile = FALSE;

    for (int attempt = 0; attempt < VISIBLE_WILD_SPAWN_TRIES; attempt++) {
        int dx = (int)LCRNG_RandMod(VISIBLE_WILD_SPAWN_MAX_DIST * 2 + 1) - VISIBLE_WILD_SPAWN_MAX_DIST;
        int dz = (int)LCRNG_RandMod(VISIBLE_WILD_SPAWN_MAX_DIST * 2 + 1) - VISIBLE_WILD_SPAWN_MAX_DIST;

        if (VisibleWildSpawner_ChebyshevDistance(dx, dz, 0, 0) < VISIBLE_WILD_SPAWN_MIN_DIST) {
            continue;
        }

        x = playerX + dx;
        z = playerZ + dz;

        if (VisibleWildSpawner_IsTileValidForSpawn(spawner, x, z)) {
            foundTile = TRUE;
            break;
        }
    }

    if (!foundTile) {
        return FALSE;
    }

    // Build the ObjectEvent by hand with a distinct localID per wild. Every
    // wild added through MapObjectMan_AddMapObject shares localID 0, and the
    // no-script branch of AddMapObjectFromHeader reuses a live object with
    // the same localID, so distinct localIDs keep the six wilds independent.
    ObjectEvent objectEvent;

    ObjectEvent_SetLocalID(&objectEvent, VISIBLE_WILD_FIRST_LOCAL_ID + index);
    ObjectEvent_SetGraphicsID(&objectEvent, graphicsID);
    ObjectEvent_SetMovementType(&objectEvent, MOVEMENT_TYPE_WILD_WANDER);
    ObjectEvent_SetTrainerType(&objectEvent, 0);
    ObjectEvent_SetHiddenFlag(&objectEvent, 0);
    ObjectEvent_SetScript(&objectEvent, 0);
    ObjectEvent_SetInitialDir(&objectEvent, LCRNG_RandMod(4));
    ObjectEvent_SetDataAt(&objectEvent, 0, 0);
    ObjectEvent_SetDataAt(&objectEvent, 0, 1);
    ObjectEvent_SetDataAt(&objectEvent, 0, 2);
    ObjectEvent_SetMovementRangeX(&objectEvent, 0);
    ObjectEvent_SetMovementRangeZ(&objectEvent, 0);
    ObjectEvent_SetX(&objectEvent, x);
    ObjectEvent_SetZ(&objectEvent, z);
    ObjectEvent_SetY(&objectEvent, 0);

    MapObject *mapObj = MapObjectMan_AddMapObjectFromHeader(fieldSystem->mapObjMan, &objectEvent, MAP_HEADER_ROUTE_201);

    if (mapObj == NULL) {
        return FALSE;
    }

    VisibleWild *wild = &spawner->wilds[index];

    wild->active = TRUE;
    wild->triggered = FALSE;
    wild->species = species;
    wild->level = level;
    wild->isShiny = isShiny;
    wild->personality = personality;
    wild->x = x;
    wild->z = z;
    wild->localID = VISIBLE_WILD_FIRST_LOCAL_ID + index;
    wild->lifetimeFrames = VISIBLE_WILD_MIN_LIFETIME_FRAMES + LCRNG_RandMod(VISIBLE_WILD_MAX_LIFETIME_FRAMES - VISIBLE_WILD_MIN_LIFETIME_FRAMES + 1);
    wild->mapObj = mapObj;
    spawner->liveCount++;

    return TRUE;
}

void VisibleWildSpawner_Despawn(VisibleWildSpawner *spawner, int index)
{
    VisibleWild *wild = &spawner->wilds[index];

    if (!wild->active) {
        return;
    }

    // Clear the record first so a re-entrant call cannot double-free.
    MapObject *mapObj = wild->mapObj;

    wild->active = FALSE;
    wild->mapObj = NULL;

    if (mapObj != NULL) {
        MapObject_Delete(mapObj);
    }

    if (spawner->liveCount > 0) {
        spawner->liveCount--;
    }
}

void VisibleWildSpawner_DespawnAll(VisibleWildSpawner *spawner)
{
    if (spawner == NULL) {
        return;
    }

    for (int i = 0; i < VISIBLE_WILD_MAX_COUNT; i++) {
        VisibleWildSpawner_Despawn(spawner, i);
    }
}

BOOL VisibleWildSpawner_RollWild(VisibleWildSpawner *spawner, u16 *species, u8 *level, BOOL *isShiny, u32 *personality)
{
    return WildEncounters_RollGrassEncounter(spawner->fieldSystem, species, level, isShiny, personality);
}

VisibleWild *VisibleWildSpawner_GetWildAt(VisibleWildSpawner *spawner, int x, int z)
{
    if (spawner == NULL) {
        return NULL;
    }

    for (int i = 0; i < VISIBLE_WILD_MAX_COUNT; i++) {
        VisibleWild *wild = &spawner->wilds[i];

        if (wild->active && wild->x == x && wild->z == z) {
            return wild;
        }
    }

    return NULL;
}

VisibleWild *VisibleWildSpawner_GetWildByMapObject(VisibleWildSpawner *spawner, const MapObject *mapObj)
{
    if (spawner == NULL || mapObj == NULL) {
        return NULL;
    }

    for (int i = 0; i < VISIBLE_WILD_MAX_COUNT; i++) {
        VisibleWild *wild = &spawner->wilds[i];

        if (wild->active && wild->mapObj == mapObj) {
            return wild;
        }
    }

    return NULL;
}

VisibleWild *VisibleWildSpawner_GetFacingWild(VisibleWildSpawner *spawner)
{
    if (spawner == NULL) {
        return NULL;
    }

    FieldSystem *fieldSystem = spawner->fieldSystem;

    if (fieldSystem == NULL || fieldSystem->playerAvatar == NULL) {
        return NULL;
    }

    int playerX = PlayerAvatar_GetXPos(fieldSystem->playerAvatar);
    int playerZ = PlayerAvatar_GetZPos(fieldSystem->playerAvatar);
    int facingDir = PlayerAvatar_GetFacingDir(fieldSystem->playerAvatar);

    return VisibleWildSpawner_GetWildAt(spawner, playerX + MapObject_GetDxFromDir(facingDir), playerZ + MapObject_GetDzFromDir(facingDir));
}

BOOL VisibleWildSpawner_IsActive(FieldSystem *fieldSystem)
{
    return fieldSystem != NULL && fieldSystem->visibleWildSpawner != NULL;
}

// Walk-into trigger: the player is facing a live wild on the adjacent tile
// and holding the D-pad toward it. The step is blocked because wilds are
// solid objects, so holding the direction is the walk-into attempt. The
// A-press trigger lives in FieldInput_Process, which calls
// VisibleWildSpawner_GetFacingWild directly.
BOOL VisibleWildSpawner_CheckTrigger(VisibleWildSpawner *spawner)
{
    VisibleWild *wild = VisibleWildSpawner_GetFacingWild(spawner);

    if (wild == NULL || wild->triggered) {
        return FALSE;
    }

    FieldSystem *fieldSystem = spawner->fieldSystem;
    int facingDir = PlayerAvatar_GetFacingDir(fieldSystem->playerAvatar);

    switch (facingDir) {
    case DIR_NORTH:
        if (!JOY_HELD(PAD_KEY_UP)) {
            return FALSE;
        }
        break;
    case DIR_SOUTH:
        if (!JOY_HELD(PAD_KEY_DOWN)) {
            return FALSE;
        }
        break;
    case DIR_WEST:
        if (!JOY_HELD(PAD_KEY_LEFT)) {
            return FALSE;
        }
        break;
    case DIR_EAST:
        if (!JOY_HELD(PAD_KEY_RIGHT)) {
            return FALSE;
        }
        break;
    default:
        return FALSE;
    }

    VisibleWildSpawner_OnWildTriggered(spawner, wild);
    return TRUE;
}

// Lead step-out (Phase B Step 4). Spawns the lead Pokemon on the player's
// tile, facing the wild, and picks the side tile it steps out to: the
// player's left first (counter-clockwise from the direction to the wild),
// then the right. The chosen step direction is written to stepDirOut.
// Returns NULL (no lead) when the lead species has no overworld sprite,
// when both side tiles are unusable, or when the object cannot be created.
MapObject *VisibleWildSpawner_SpawnLead(VisibleWildSpawner *spawner, VisibleWild *wild, u16 leadSpecies, int *stepDirOut)
{
    if (spawner == NULL || wild == NULL || stepDirOut == NULL) {
        return NULL;
    }

    FieldSystem *fieldSystem = spawner->fieldSystem;

    if (fieldSystem == NULL || fieldSystem->playerAvatar == NULL) {
        return NULL;
    }

    int graphicsID = VisibleWildSpawner_LeadGraphicsIDForSpecies(leadSpecies);

    if (graphicsID == -1) {
        return NULL;
    }

    int playerX = PlayerAvatar_GetXPos(fieldSystem->playerAvatar);
    int playerZ = PlayerAvatar_GetZPos(fieldSystem->playerAvatar);
    int dirToWild = VisibleWildSpawner_DirFromPlayerToWild(fieldSystem, wild);
    int sideDirs[2] = {
        VisibleWildSpawner_RotateCounterClockwise(dirToWild),
        VisibleWildSpawner_RotateClockwise(dirToWild),
    };
    int stepDir = DIR_NONE;

    MapObject *playerObj = PlayerAvatar_GetMapObject(fieldSystem->playerAvatar);

    for (int i = 0; i < 2; i++) {
        int x = playerX + MapObject_GetDxFromDir(sideDirs[i]);
        int z = playerZ + MapObject_GetDzFromDir(sideDirs[i]);

        if (TerrainCollisionManager_CheckCollision(fieldSystem, x, z)) {
            continue;
        }

        // Free of live objects (the same check the spawner uses for spawn
        // tiles). This also excludes the player's own tile and the wild's
        // tile.
        if (sub_02063F00(playerObj, x, MapObject_GetY(playerObj), z)) {
            continue;
        }

        if (!MapHeaderData_IsPosFreeOfObjectEvents(fieldSystem, x, z)) {
            continue;
        }

        stepDir = sideDirs[i];
        break;
    }

    if (stepDir == DIR_NONE) {
        return NULL;
    }

    *stepDirOut = stepDir;

    // Hand-built ObjectEvent with the reserved lead localID, mirroring the
    // wild spawn pattern. The lead starts on the player's tile and steps
    // out to the side tile in the intro task; spawning on the player's tile
    // is legal because AddMapObjectFromHeader does not check tile collision
    // on creation. MOVEMENT_TYPE_NONE is inert: its table entry
    // (Unk_020EDF0C, index 0 of Unk_020EE3A8 in src/unk_020EDBAC.c) is four
    // empty functions (sub_020633E0/E4/E8/EC in src/map_object.c), so the
    // lead never wanders on its own.
    ObjectEvent objectEvent;

    ObjectEvent_SetLocalID(&objectEvent, VISIBLE_WILD_LEAD_LOCAL_ID);
    ObjectEvent_SetGraphicsID(&objectEvent, graphicsID);
    ObjectEvent_SetMovementType(&objectEvent, MOVEMENT_TYPE_NONE);
    ObjectEvent_SetTrainerType(&objectEvent, 0);
    ObjectEvent_SetHiddenFlag(&objectEvent, 0);
    ObjectEvent_SetScript(&objectEvent, 0);
    ObjectEvent_SetInitialDir(&objectEvent, dirToWild);
    ObjectEvent_SetDataAt(&objectEvent, 0, 0);
    ObjectEvent_SetDataAt(&objectEvent, 0, 1);
    ObjectEvent_SetDataAt(&objectEvent, 0, 2);
    ObjectEvent_SetMovementRangeX(&objectEvent, 0);
    ObjectEvent_SetMovementRangeZ(&objectEvent, 0);
    ObjectEvent_SetX(&objectEvent, playerX);
    ObjectEvent_SetZ(&objectEvent, playerZ);
    ObjectEvent_SetY(&objectEvent, 0);

    return MapObjectMan_AddMapObjectFromHeader(fieldSystem->mapObjMan, &objectEvent, MAP_HEADER_ROUTE_201);
}

// Phase B intro sequence (Step 4: lead step-out). States:
// 0 — wild faces the player, player faces the wild, "!" emote + cry, poll
//     the emote until done, then spawn the lead.
// 1 — lead steps out to the side tile and faces the wild (or advances
//     immediately when there is no lead).
// 2 — the beat: hold both Pokemon on screen for VISIBLE_WILD_INTRO_BEAT_FRAMES.
// 3 — hand off to the standard wild battle with the exact pre-rolled wild.
BOOL FieldTask_VisibleWildIntro(FieldTask *task)
{
    FieldSystem *fieldSystem = FieldTask_GetFieldSystem(task);
    VisibleWildIntro *intro = FieldTask_GetEnv(task);
    int *state = FieldTask_GetState(task);
    VisibleWildSpawner *spawner = intro->spawner;
    VisibleWild *wild = &spawner->wilds[intro->wildIndex];

    switch (*state) {
    case 0:
        if (intro->exclaimAnim == NULL) {
            // First call in this state: face, "!", cry. The emote is
            // started once and polled on later calls.
            int dirToWild = VisibleWildSpawner_DirFromPlayerToWild(fieldSystem, wild);
            int dirToPlayer = VisibleWildSpawner_OppositeDir(dirToWild);

            intro->dirToWild = dirToWild;

            MapObject_TryFaceAndTurn(wild->mapObj, dirToPlayer);

            // Turn the player to face the wild too. This only writes the
            // avatar map object's facing/moving direction (the same fields
            // the avatar system itself reads), and movement is paused, so
            // it does not fight the avatar system; the Step 5 playtest
            // still needs to confirm the turn reads on screen.
            if (PlayerAvatar_GetFacingDir(fieldSystem->playerAvatar) != dirToWild) {
                MapObject_TryFaceAndTurn(PlayerAvatar_GetMapObject(fieldSystem->playerAvatar),
                    dirToWild);
            }

            intro->exclaimAnim = ov5_021F5D8C(wild->mapObj, 0, 1, 0);
            Sound_PlayPokemonCry(wild->species, 0);

            if (intro->exclaimAnim == NULL) {
                (*state)++;
            }

            return FALSE;
        }

        if (ov5_021F5C4C(intro->exclaimAnim) != 1) {
            return FALSE;
        }

        OverworldAnimManager_Finish(intro->exclaimAnim);
        intro->exclaimAnim = NULL;

        // Spawn the lead now that the emote is done. A NULL result just
        // means no lead for this fight; the intro runs on without one.
        Pokemon *leadMon = Party_FindFirstEligibleBattler(SaveData_GetParty(fieldSystem->saveData));

        if (leadMon != NULL) {
            u16 leadSpecies = Pokemon_GetValue(leadMon, MON_DATA_SPECIES, NULL);

            // No lead sprite varies by form for the species in the table,
            // so the form is read for completeness and not used.
            (void)Pokemon_GetValue(leadMon, MON_DATA_FORM, NULL);
            intro->leadMapObj = VisibleWildSpawner_SpawnLead(spawner, wild, leadSpecies,
                &intro->leadStepDir);
        }

        (*state)++;
        break;

    case 1:
        // Lead step-out: one normal walk step to the side tile SpawnLead
        // picked, using the trainer-approach mechanism, then face the wild.
        // No lead means no step; advance immediately.
        if (intro->leadMapObj == NULL) {
            (*state)++;
            break;
        }

        if (!intro->leadStepStarted) {
            // Wait until the object can take an animation code, as the
            // trainer approach does; do not advance until the step is set.
            if (LocalMapObj_IsAnimationSet(intro->leadMapObj) == FALSE) {
                return FALSE;
            }

            LocalMapObj_SetAnimationCode(intro->leadMapObj,
                MovementAction_TurnActionTowardsDir(intro->leadStepDir, MOVEMENT_ACTION_WALK_NORMAL_NORTH));
            intro->leadStepStarted = TRUE;
            return FALSE;
        }

        if (LocalMapObj_CheckAnimationFinished(intro->leadMapObj) == FALSE) {
            return FALSE;
        }

        MapObject_TryFaceAndTurn(intro->leadMapObj, intro->dirToWild);
        (*state)++;
        break;

    case 2:
        intro->delayFrames++;

        if (intro->delayFrames >= VISIBLE_WILD_INTRO_BEAT_FRAMES) {
            (*state)++;
        }

        break;

    case 3: {
        // Stash the lead on the spawner, then free the env BEFORE the jump:
        // FieldTask_InitJump replaces the task env without freeing the old
        // one.
        spawner->leadMapObj = intro->leadMapObj;
        Heap_Free(intro);

        FieldBattleDTO *dto = FieldBattleDTO_New(HEAP_ID_FIELD2, BATTLE_TYPE_WILD_MON);

        FieldBattleDTO_Init(dto, fieldSystem);
        RadarChain_Clear(fieldSystem->chain);
        CreateWildMon_ScriptedWithPersonality(fieldSystem, wild->species, wild->level, wild->personality,
            dto);
        Encounter_StartVsWild(fieldSystem, task, dto);
        break;
    }
    }

    return FALSE;
}

// Phase B trigger handoff. Guards against a running FieldTask (a wild can
// step toward the player while a script task runs), freezes the world
// immediately, suspends the spawner, records the fight, and starts the
// intro FieldTask, which owns all presentation from here on.
void VisibleWildSpawner_OnWildTriggered(VisibleWildSpawner *spawner, VisibleWild *wild)
{
    if (spawner == NULL || spawner->fieldSystem == NULL || spawner->fieldSystem->playerAvatar == NULL) {
        return;
    }

    if (wild == NULL || wild->triggered || wild->mapObj == NULL) {
        return;
    }

    FieldSystem *fieldSystem = spawner->fieldSystem;

    // Guard: FieldSystem_CreateTask asserts no task is running. If one is,
    // return without setting triggered; the wild stays live and re-triggers
    // on its next step attempt or when the player moves.
    if (FieldSystem_IsRunningTask(fieldSystem)) {
        return;
    }

    int wildIndex = -1;

    for (int i = 0; i < VISIBLE_WILD_MAX_COUNT; i++) {
        if (&spawner->wilds[i] == wild) {
            wildIndex = i;
            break;
        }
    }

    if (wildIndex == -1) {
        return;
    }

    VisibleWildIntro *intro = Heap_Alloc(HEAP_ID_FIELD2, sizeof(VisibleWildIntro));

    if (intro == NULL) {
        return;
    }

    memset(intro, 0, sizeof(VisibleWildIntro));
    intro->spawner = spawner;
    intro->wildIndex = wildIndex;
    intro->leadStepDir = DIR_NONE;
    intro->dirToWild = DIR_NONE;

    MapObjectMan_PauseAllMovement(fieldSystem->mapObjMan);
    spawner->suspended = TRUE;
    spawner->battleActive = TRUE;
    spawner->foughtWildIndex = wildIndex;
    wild->triggered = TRUE;

    FieldSystem_CreateTask(fieldSystem, FieldTask_VisibleWildIntro, intro);
}

// Called by the wild movement step when a wild tries to step onto the
// player's tile. The step itself is refused by collision; this fires the
// trigger handoff for that wild.
void VisibleWildSpawner_TriggerWildByMapObject(VisibleWildSpawner *spawner, const MapObject *mapObj)
{
    VisibleWild *wild = VisibleWildSpawner_GetWildByMapObject(spawner, mapObj);

    if (wild != NULL) {
        VisibleWildSpawner_OnWildTriggered(spawner, wild);
    }
}

// Called from FieldTask_WildEncounter state 4 after a visible-wild battle
// ends in a win, a run, or a capture. (The lose path blackouts and tears
// the map down instead, so it never reaches here.) resultMask is passed
// for future use; win, run, and capture all remove the fought wild.
void VisibleWildSpawner_OnBattleEnded(VisibleWildSpawner *spawner, int resultMask)
{
    (void)resultMask;

    if (spawner == NULL || !spawner->battleActive) {
        return;
    }

    if (spawner->foughtWildIndex >= 0 && spawner->foughtWildIndex < VISIBLE_WILD_MAX_COUNT) {
        VisibleWildSpawner_Despawn(spawner, spawner->foughtWildIndex);
    }

    if (spawner->leadMapObj != NULL) {
        MapObject_Delete(spawner->leadMapObj);
        spawner->leadMapObj = NULL;
    }

    spawner->battleActive = FALSE;
    spawner->foughtWildIndex = -1;
    spawner->suspended = FALSE; // resume the tick last
}

static BOOL VisibleWildSpawner_IsTileValidForSpawn(VisibleWildSpawner *spawner, int x, int z)
{
    FieldSystem *fieldSystem = spawner->fieldSystem;
    u8 tileBehavior = TerrainCollisionManager_GetTileBehavior(fieldSystem, x, z);

    // Route 201's grass carries the tall-grass behavior; very tall grass is
    // accepted as well so the spawner works whichever of the two the map's
    // grass tiles use. A tile carries exactly one behavior byte, so a grass
    // tile is by definition not surfable, not a door, not a warp, and not a
    // ledge jump tile.
    if (!TileBehavior_IsTallGrass(tileBehavior) && !TileBehavior_IsVeryTallGrass(tileBehavior)) {
        return FALSE;
    }

    if (TerrainCollisionManager_CheckCollision(fieldSystem, x, z)) {
        return FALSE;
    }

    if (!MapHeaderData_IsPosFreeOfObjectEvents(fieldSystem, x, z)) {
        return FALSE;
    }

    // Free of live objects (NPCs, the player, other wilds): sub_02063F00
    // reports any live object on the tile.
    MapObject *playerObj = PlayerAvatar_GetMapObject(fieldSystem->playerAvatar);

    if (sub_02063F00(playerObj, x, MapObject_GetY(playerObj), z)) {
        return FALSE;
    }

    // Free of other wilds: no live wild within 2 tiles (Chebyshev distance).
    for (int i = 0; i < VISIBLE_WILD_MAX_COUNT; i++) {
        VisibleWild *wild = &spawner->wilds[i];

        if (wild->active && VisibleWildSpawner_ChebyshevDistance(wild->x, wild->z, x, z) <= 2) {
            return FALSE;
        }
    }

    return TRUE;
}

static int VisibleWildSpawner_GraphicsIDForSpecies(u16 species)
{
    for (u32 i = 0; i < sizeof(sVisibleWildSpeciesGraphics) / sizeof(sVisibleWildSpeciesGraphics[0]); i++) {
        if (sVisibleWildSpeciesGraphics[i].species == species) {
            return sVisibleWildSpeciesGraphics[i].graphicsID;
        }
    }

    return -1;
}

static int VisibleWildSpawner_LeadGraphicsIDForSpecies(u16 species)
{
    for (u32 i = 0; i < sizeof(sVisibleWildLeadSpeciesGraphics) / sizeof(sVisibleWildLeadSpeciesGraphics[0]);
         i++) {
        if (sVisibleWildLeadSpeciesGraphics[i].species == species) {
            return sVisibleWildLeadSpeciesGraphics[i].graphicsID;
        }
    }

    return -1;
}

static int VisibleWildSpawner_DirFromPlayerToWild(FieldSystem *fieldSystem, VisibleWild *wild)
{
    int playerX = PlayerAvatar_GetXPos(fieldSystem->playerAvatar);
    int playerZ = PlayerAvatar_GetZPos(fieldSystem->playerAvatar);

    if (wild->x > playerX) {
        return DIR_EAST;
    } else if (wild->x < playerX) {
        return DIR_WEST;
    } else if (wild->z > playerZ) {
        return DIR_SOUTH;
    } else {
        return DIR_NORTH;
    }
}

static int VisibleWildSpawner_OppositeDir(int dir)
{
    switch (dir) {
    case DIR_NORTH:
        return DIR_SOUTH;
    case DIR_SOUTH:
        return DIR_NORTH;
    case DIR_WEST:
        return DIR_EAST;
    case DIR_EAST:
    default:
        return DIR_WEST;
    }
}

static int VisibleWildSpawner_RotateCounterClockwise(int dir)
{
    switch (dir) {
    case DIR_NORTH:
        return DIR_WEST;
    case DIR_WEST:
        return DIR_SOUTH;
    case DIR_SOUTH:
        return DIR_EAST;
    case DIR_EAST:
    default:
        return DIR_NORTH;
    }
}

static int VisibleWildSpawner_RotateClockwise(int dir)
{
    switch (dir) {
    case DIR_NORTH:
        return DIR_EAST;
    case DIR_EAST:
        return DIR_SOUTH;
    case DIR_SOUTH:
        return DIR_WEST;
    case DIR_WEST:
    default:
        return DIR_NORTH;
    }
}

static int VisibleWildSpawner_ChebyshevDistance(int x1, int z1, int x2, int z2)
{
    int dx = x1 - x2;
    int dz = z1 - z2;

    if (dx < 0) {
        dx = -dx;
    }

    if (dz < 0) {
        dz = -dz;
    }

    return dx > dz ? dx : dz;
}
