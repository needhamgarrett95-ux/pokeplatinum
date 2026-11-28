#include "overlay005/visible_wild_spawner.h"

#include <nitro.h>
#include <string.h>

#include "constants/heap.h"
#include "constants/fieldmap.h"
#include "constants/map_object.h"
#include "constants/species.h"
#include "generated/movement_types.h"
#include "generated/object_events_gfx.h"

#include "struct_defs/events.h"

#include "field/field_system.h"

#include "overlay006/wild_encounters.h"

#include "heap.h"
#include "inlines.h"
#include "map_header.h"
#include "map_header_data.h"
#include "map_object.h"
#include "map_object_move.h"
#include "map_tile_behavior.h"
#include "math_util.h"
#include "player_avatar.h"
#include "sys_task.h"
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

BOOL VisibleWildSpawner_IsActive(FieldSystem *fieldSystem)
{
    return fieldSystem != NULL && fieldSystem->visibleWildSpawner != NULL;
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
