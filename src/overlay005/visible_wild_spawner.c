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
#include "player_avatar.h"
#include "pokeradar.h"
#include "sound_playback.h"
#include "sys_task.h"
#include "system.h"
#include "terrain_collision_manager.h"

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

static BOOL VisibleWildSpawner_IsTileValidForSpawn(VisibleWildSpawner *spawner, int x, int z);
static int VisibleWildSpawner_GraphicsIDForSpecies(u16 species);
static int VisibleWildSpawner_ChebyshevDistance(int x1, int z1, int x2, int z2);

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

// Phase B intro sequence (no lead yet — Step 4). States:
// 0 — wild faces the player, player faces the wild, "!" emote + cry, poll
//     the emote until done.
// 1 — lead step-out (not implemented yet); advances immediately.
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
            int playerX = PlayerAvatar_GetXPos(fieldSystem->playerAvatar);
            int playerZ = PlayerAvatar_GetZPos(fieldSystem->playerAvatar);
            int dirToWild;
            int dirToPlayer;

            if (wild->x > playerX) {
                dirToWild = DIR_EAST;
                dirToPlayer = DIR_WEST;
            } else if (wild->x < playerX) {
                dirToWild = DIR_WEST;
                dirToPlayer = DIR_EAST;
            } else if (wild->z > playerZ) {
                dirToWild = DIR_SOUTH;
                dirToPlayer = DIR_NORTH;
            } else {
                dirToWild = DIR_NORTH;
                dirToPlayer = DIR_SOUTH;
            }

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
        (*state)++;
        break;

    case 1:
        // No lead yet (Step 4); advance immediately.
        (*state)++;
        break;

    case 2:
        intro->delayFrames++;

        if (intro->delayFrames >= VISIBLE_WILD_INTRO_BEAT_FRAMES) {
            (*state)++;
        }

        break;

    case 3: {
        // Stash the lead (NULL for now) on the spawner, then free the env
        // BEFORE the jump: FieldTask_InitJump replaces the task env without
        // freeing the old one.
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
