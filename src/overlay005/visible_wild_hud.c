#include "overlay005/visible_wild_hud.h"

#include <nitro.h>
#include <stdlib.h>
#include <string.h>

#include "constants/battle.h"
#include "constants/graphics.h"
#include "constants/heap.h"
#include "constants/items.h"
#include "constants/pokemon.h"
#include "constants/string.h"

// S32_MIN is defined locally in src/battle/healthbox.c, not globally;
// replicate the same value here for the gauge-animation sentinel.
#define S32_MIN -2147483648

#include "battle/battle_context.h"
#include "battle/battle_mon.h"
#include "struct_defs/battle_system.h"

#include "bg_window.h"
#include "font_special_chars.h"
#include "game_overlay.h"
#include "generated/genders.h"
#include "global/assert.h"
#include "heap.h"
#include "math_util.h"
#include "narc.h"
#include "overlay005/sprite_resource_manager.h"
#include "sprite.h"
#include "sprite_resource.h"
#include "sprite_system.h"
#include "sprite_transfer.h"
#include "sprite_util.h"
#include "string_gf.h"
#include "text.h"
#include "unk_0208C098.h"

#include "res/graphics/battle/sprites.naix"

// sHealthBoxPartsBitmap is the healthbox "parts" tile data (HP fill
// patterns, level icons, status icons), generated from
// res/graphics/battle/healthbox/healthbox_parts.png by nitrogfx -embed
// into res/graphics/battle/healthbox/healthbox_parts.4bpp.h. That header
// defines it as a non-static global, so it cannot be included in a second
// overlay (the linker reports it multiply-defined). It is defined once, in
// the battle overlay (src/battle/healthbox.c), and declared extern here.
// It is only ever read while the battle overlay is loaded: the HUD is
// created after Overlay_LoadByID(battle) and destroyed before
// Overlay_UnloadByID(battle), so the address is valid for every access.
extern const u8 sHealthBoxPartsBitmap[];

// ---------------------------------------------------------------------------
// NCER cell bounds (Phase C Step 3).
//
// Verified firsthand from the cell sources that generate the NCERs:
//   res/graphics/battle/healthbox/tall_cell.json
//   res/graphics/battle/healthbox/short_cell.json
//
// Tall cell (player healthbox): 2 OAM entries, each 64x64 (Shape 0,
// Size 3), at X -64 and X 0, Y -32. So the cell spans x -64..+64 and
// y -32..+32: 128 px wide, 64 px tall, CENTER-anchored (the sprite
// position is the cell centre, not the top-left corner).
//
// Short cell (enemy healthbox): 2 OAM entries, each 64x64, at X -64 and
// X 0, Y -28. So the cell spans x -64..+64 and y -28..+36: 128 px wide,
// 64 px tall, anchored 28 px above the top and 36 px below the bottom
// (the anchor is NOT the vertical centre for the short cell).
//
// Adjusted anchors (starting anchors from the locked spec, corrected
// for the centre anchoring so nothing clips off the 256x192 top screen
// and the player box clears the BG_LAYER_MAIN_3 field message window,
// whose top is pixel y = 152):
//   Enemy  (64, 28): spans x 0..128, y 0..64. The starting y = 26 would
//                    clip 2 px off the top (26 - 28 = -2), so y = 28.
//   Player (192, 120): spans x 128..256, y 88..152. Right edge exactly
//                    at 256 (no clip); bottom exactly at 152 (the
//                    message window top, no overlap). No adjustment.
// ---------------------------------------------------------------------------
#define VISIBLE_WILD_HUD_ENEMY_X   64
#define VISIBLE_WILD_HUD_ENEMY_Y   28
#define VISIBLE_WILD_HUD_PLAYER_X  192
#define VISIBLE_WILD_HUD_PLAYER_Y  120

#define VISIBLE_WILD_HUD_MAX_SPRITES 3 // 2 healthboxes + 1 Poke Ball (Phase D)

// Phase D: max distinct ball types whose graphics may be loaded in one
// battle. The manager capacities below allow this many ball resource
// sets on top of the two healthboxes.
#define VISIBLE_WILD_HUD_MAX_BALL_TYPES 4

// Phase D: ball throw graphics. Exact copy of sBallThrowGraphics
// (src/battle_anim/ov12_02235E94.c:125-147), which is static to the
// battle_anim overlay (overlay 12) and cannot be referenced from here.
// Each row is {NCGR_lz, NCLR, NCER_lz, NANR_lz} for one ball, in item
// order (Master, Ultra, Great, Poke, Safari, Net, Dive, Nest, Repeat,
// Timer, Luxury, Premier, Dusk, Heal, Quick, Cherish, Park, Mud, Bait,
// Bait). The row index is ballItem - ITEM_MASTER_BALL, matching
// ov12_02235E94 (which returns ballID - 1 for ballID 1..17). The
// resource IDs come from res/graphics/battle/sprites.naix (included
// above), the same NARC the healthboxes load from.
// clang-format off
static const int sVisibleWildHudBallThrowGraphics[][4] = {
    { ball_throws_master_ball_NCGR_lz,  ball_throws_master_ball_NCLR,  ball_throws_shared_cell_NCER_lz_2,  ball_throws_shared_anim_NANR_lz_1          },
    { ball_throws_ultra_ball_NCGR_lz,   ball_throws_ultra_ball_NCLR,   ball_throws_shared_cell_NCER_lz_3,  ball_throws_shared_anim_NANR_lz_2          },
    { ball_throws_great_ball_NCGR_lz,   ball_throws_great_ball_NCLR,   ball_throws_shared_cell_NCER_lz_4,  ball_throws_shared_anim_NANR_lz_3          },
    { ball_throws_poke_ball_NCGR_lz,    ball_throws_poke_ball_NCLR,    ball_throws_shared_cell_NCER_lz_1,  ball_throws_shared_anim_NANR_lz            },
    { ball_throws_safari_ball_NCGR_lz,  ball_throws_safari_ball_NCLR,  ball_throws_shared_cell_NCER_lz_5,  ball_throws_shared_anim_NANR_lz_4          },
    { ball_throws_net_ball_NCGR_lz,     ball_throws_net_ball_NCLR,     ball_throws_shared_cell_NCER_lz_6,  ball_throws_shared_anim_NANR_lz_5          },
    { ball_throws_dive_ball_NCGR_lz,    ball_throws_dive_ball_NCLR,    ball_throws_shared_cell_NCER_lz_7,  ball_throws_shared_anim_NANR_lz_6          },
    { ball_throws_nest_ball_NCGR_lz,    ball_throws_nest_ball_NCLR,    ball_throws_shared_cell_NCER_lz_8,  ball_throws_shared_anim_NANR_lz_7          },
    { ball_throws_repeat_ball_NCGR_lz,  ball_throws_repeat_ball_NCLR,  ball_throws_shared_cell_NCER_lz_9,  ball_throws_shared_anim_NANR_lz_8          },
    { ball_throws_timer_ball_NCGR_lz,   ball_throws_timer_ball_NCLR,   ball_throws_shared_cell_NCER_lz_10, ball_throws_shared_anim_NANR_lz_9          },
    { ball_throws_luxury_ball_NCGR_lz,  ball_throws_luxury_ball_NCLR,  ball_throws_shared_cell_NCER_lz_11, ball_throws_shared_anim_NANR_lz_10         },
    { ball_throws_premier_ball_NCGR_lz, ball_throws_premier_ball_NCLR, ball_throws_shared_cell_NCER_lz_12, ball_throws_shared_anim_NANR_lz_11         },
    { ball_throws_dusk_ball_NCGR_lz,    ball_throws_dusk_ball_NCLR,    ball_throws_shared_cell_NCER_lz_14, ball_throws_quick_dusk_heal_anim_NANR_lz_1 },
    { ball_throws_heal_ball_NCGR_lz,    ball_throws_heal_ball_NCLR,    ball_throws_shared_cell_NCER_lz_15, ball_throws_quick_dusk_heal_anim_NANR_lz_2 },
    { ball_throws_quick_ball_NCGR_lz,   ball_throws_quick_ball_NCLR,   ball_throws_shared_cell_NCER_lz_13, ball_throws_quick_dusk_heal_anim_NANR_lz   },
    { ball_throws_cherish_ball_NCGR_lz, ball_throws_cherish_ball_NCLR, ball_throws_shared_cell_NCER_lz_16, ball_throws_shared_anim_NANR_lz_12         },
    { ball_throws_park_ball_NCGR_lz,    ball_throws_park_ball_NCLR,    ball_throws_shared_cell_NCER_lz_17, ball_throws_shared_anim_NANR_lz_13         },
    { ball_throws_mud_NCGR_lz,          ball_throws_mud_NCLR,          ball_throws_mud_cell_NCER_lz,       ball_throws_mud_anim_NANR_lz               },
    { ball_throws_bait_NCGR_lz,         ball_throws_bait_NCLR,         ball_throws_shared_cell_NCER_lz_18, ball_throws_bait_anim_NANR_lz              },
    { ball_throws_bait_NCGR_lz,         ball_throws_bait_NCLR,         ball_throws_shared_cell_NCER_lz_18, ball_throws_bait_anim_NANR_lz              },
};
// clang-format on

// Healthbox constants (src/battle/healthbox.c).
#define HEALTHBOX_WINDOW_BLOCK_SIZE   32
#define HEALTHBOX_HP_CELL_COUNT       6
#define HEALTHBOX_NAME_BLOCK_COUNT_X  8
#define HEALTHBOX_NAME_BLOCK_COUNT_Y  2
#define HEALTHBOX_NAME_WINDOW_OFFSET  0
#define HEALTHBOX_NAME_BACKGROUND_COLOR 0xF
#define HEALTHBOX_NAME_TEXT_COLOR     TEXT_COLOR(14, 2, HEALTHBOX_NAME_BACKGROUND_COLOR)
#define HEALTHBOX_MAIN_PALETTE_RESID  20006

// Healthbox types (src/battle/healthbox.c: HEALTHBOX_TYPE_*). Only the
// two solo types are used by the HUD.
#define VISIBLE_WILD_HUD_TYPE_PLAYER_SOLO 0
#define VISIBLE_WILD_HUD_TYPE_ENEMY_SOLO  1

// HealthBoxPart indices (src/battle/healthbox.c:82-158, enum
// HealthBoxPart). Only the parts Step 3 v1 draws are listed.
#define HEALTHBOX_PART_HP_GREEN_FILL_0        2
#define HEALTHBOX_PART_HP_YELLOW_FILL_0       11
#define HEALTHBOX_PART_HP_RED_FILL_0          20
#define HEALTHBOX_PART_LEVEL_FEMALE_TOP_0     60
#define HEALTHBOX_PART_LEVEL_MALE_TOP_0       62
#define HEALTHBOX_PART_LEVEL_GENDERLESS_TOP_0 64
#define HEALTHBOX_PART_LEVEL_FEMALE_BOTTOM_0  72
#define HEALTHBOX_PART_LEVEL_MALE_BOTTOM_0    74
#define HEALTHBOX_PART_LEVEL_GENDERLESS_BOTTOM_0 76

typedef struct VRAMTransfer {
    u16 pos;
    u16 size;
} VRAMTransfer;

// VRAM transfer tables (src/battle/healthbox.c:199-405). Exact copies of
// the PLAYER_SOLO [0] and ENEMY_SOLO [1] rows only; the other four rows
// (doubles slots) are not used by the HUD. HEALTHBOX_WINDOW_BLOCK_SIZE
// is 32, so the products below are the literal byte offsets.
static const VRAMTransfer sBattlerNameVRAMTransfer[2][4] = {
    [VISIBLE_WILD_HUD_TYPE_PLAYER_SOLO] = {
        { 19 * HEALTHBOX_WINDOW_BLOCK_SIZE, 5 * HEALTHBOX_WINDOW_BLOCK_SIZE },
        { 27 * HEALTHBOX_WINDOW_BLOCK_SIZE, 5 * HEALTHBOX_WINDOW_BLOCK_SIZE },
        { 80 * HEALTHBOX_WINDOW_BLOCK_SIZE, 3 * HEALTHBOX_WINDOW_BLOCK_SIZE },
        { 88 * HEALTHBOX_WINDOW_BLOCK_SIZE, 3 * HEALTHBOX_WINDOW_BLOCK_SIZE },
    },
    [VISIBLE_WILD_HUD_TYPE_ENEMY_SOLO] = {
        { 17 * HEALTHBOX_WINDOW_BLOCK_SIZE, 7 * HEALTHBOX_WINDOW_BLOCK_SIZE },
        { 25 * HEALTHBOX_WINDOW_BLOCK_SIZE, 7 * HEALTHBOX_WINDOW_BLOCK_SIZE },
        { 80 * HEALTHBOX_WINDOW_BLOCK_SIZE, 1 * HEALTHBOX_WINDOW_BLOCK_SIZE },
        { 88 * HEALTHBOX_WINDOW_BLOCK_SIZE, 1 * HEALTHBOX_WINDOW_BLOCK_SIZE },
    },
};

static const VRAMTransfer sLevelIconVRAMTransfer[2][2] = {
    [VISIBLE_WILD_HUD_TYPE_PLAYER_SOLO] = {
        { 0xA60, 0x40 },
        { 0xB60, 0x40 },
    },
    [VISIBLE_WILD_HUD_TYPE_ENEMY_SOLO] = {
        { 0xA20, 0x40 },
        { 0xB20, 0x40 },
    },
};

static const VRAMTransfer sLevelNumberVRAMTransfer[2][2] = {
    [VISIBLE_WILD_HUD_TYPE_PLAYER_SOLO] = {
        { 0xAA0, 0x60 },
        { 0xBA0, 0x60 },
    },
    [VISIBLE_WILD_HUD_TYPE_ENEMY_SOLO] = {
        { 0xA60, 0x60 },
        { 0xB60, 0x60 },
    },
};

static const VRAMTransfer sCurrentHPNumberVRAMTransfer[2][2] = {
    [VISIBLE_WILD_HUD_TYPE_PLAYER_SOLO] = {
        { 0x0, 0x0 },
        { 0xD00, 0x60 },
    },
    [VISIBLE_WILD_HUD_TYPE_ENEMY_SOLO] = {
        { 0x620, 0x60 },
        { 0x0, 0x0 },
    },
};

static const VRAMTransfer sMaxHPNumberVRAMTransfer[2] = {
    [VISIBLE_WILD_HUD_TYPE_PLAYER_SOLO] = { 0xD80, 0x60 },
    [VISIBLE_WILD_HUD_TYPE_ENEMY_SOLO] = { 0x6A0, 0x60 },
};

static const VRAMTransfer sHPGaugeVRAMTransfer[2][2] = {
    [VISIBLE_WILD_HUD_TYPE_PLAYER_SOLO] = {
        { 0x4E0, 0x0 },
        { 0xC20, 0xC0 },
    },
    [VISIBLE_WILD_HUD_TYPE_ENEMY_SOLO] = {
        { 0x4E0, HEALTHBOX_WINDOW_BLOCK_SIZE },
        { 0xC00, 0xA0 },
    },
};

#define VRAM_TRANSFER_DST(vram, transferTable, type, index, imgProxy) ( \
    (void *)((u32)vram + transferTable[type][index].pos + imgProxy->vramLocation.baseAddrOfVram[NNS_G2D_VRAM_TYPE_2DMAIN]))

// Per-battler HUD box. Mirrors the healthbox's HP-animation state
// (curHP / damage / hpTemp) so the bar drains smoothly like vanilla.
typedef struct VisibleWildHudBox {
    ManagedSprite *managedSprite;
    int type; // VISIBLE_WILD_HUD_TYPE_PLAYER_SOLO or _ENEMY_SOLO
    int battler; // BATTLER_PLAYER_1 (0) or BATTLER_ENEMY_1 (1)
    s32 curHP; // HP the gauge is animating from (the old HP)
    s32 maxHP;
    s32 hpTemp; // animated displayed HP (S32_MIN = uninitialised)
    s32 damage; // HP change being animated (positive = HP lost)
} VisibleWildHudBox;

struct VisibleWildHud {
    SpriteResourceManager spriteManager;
    VisibleWildHudBox playerBox;
    VisibleWildHudBox enemyBox;
    FontSpecialCharsContext *specialChars;
    BattleContext *battleCtx;
    // Phase D: on-map Poke Ball sprite for the catch throw. The ball is
    // created by VisibleWildHud_LoadBall (hidden) and moved/shown by the
    // driver along the throw arc. ballLoadedItems tracks which ball
    // types have their NCGR/NCLR/NCER/NANR loaded in the manager (at
    // most VISIBLE_WILD_HUD_MAX_BALL_TYPES; the resources are freed by
    // SpriteResourceManager_Cleanup in VisibleWildHud_Delete).
    ManagedSprite *ballSprite;
    u16 ballSpriteItem; // the item the current ballSprite was built for
    u16 ballLoadedItems[VISIBLE_WILD_HUD_MAX_BALL_TYPES];
    int ballLoadedCount;
};

// ---------------------------------------------------------------------------
// Gauge math. Exact copies of the pure-integer functions from
// src/battle/healthbox.c (FillCells :1559, CalcGaugeFill :1613,
// UpdateGauge :1480). They are static to the battle overlay, so they are
// replicated here in overlay5.
// ---------------------------------------------------------------------------
static s32 VisibleWildHud_UpdateGauge(s32 max, s32 cur, s32 diff, s32 *temp, u8 size, u16 fillOffset)
{
    s32 updated, final, ratio;

    u8 corrected = size * HEALTHBOX_NAME_BLOCK_COUNT_X;

    if (*temp == S32_MIN) {
        if (max < corrected) {
            *temp = cur << 8;
        } else {
            *temp = cur;
        }
    }

    updated = cur - diff;

    if (updated < 0) {
        updated = 0;
    } else if (updated > max) {
        updated = max;
    }

    if (max < corrected) {
        if (updated == (*temp >> 8) && (*temp & 0xff) == 0) {
            return -1;
        }
    } else {
        if (updated == *temp) {
            return -1;
        }
    }

    if (max < corrected) {
        ratio = max * 0x100 / corrected;

        if (diff < 0) {
            *temp += ratio;
            final = *temp >> 8;

            if (final >= updated) {
                *temp = updated << 8;
                final = updated;
            }
        } else {
            *temp -= ratio;
            final = *temp >> 8;

            if ((*temp & 0xff) > 0) {
                final++;
            }

            if (final <= updated) {
                *temp = updated << 8;
                final = updated;
            }
        }
    } else {
        if (diff < 0) {
            *temp += fillOffset;

            if (*temp > updated) {
                *temp = updated;
            }
        } else {
            *temp -= fillOffset;

            if (*temp < updated) {
                *temp = updated;
            }
        }

        final = *temp;
    }

    return final;
}

static u8 VisibleWildHud_FillCells(s32 max, s32 cur, s32 diff, s32 *temp, u8 *cells, u8 cellNum)
{
    int cell;
    u32 offset, pixels, final;
    s32 updated = cur - diff;

    if (updated < 0) {
        updated = 0;
    } else if (updated > max) {
        updated = max;
    }

    offset = 8 * cellNum;

    for (cell = 0; cell < cellNum; cell++) {
        cells[cell] = 0;
    }

    if (max < offset) {
        pixels = (*temp * offset / max) >> 8;
    } else {
        pixels = *temp * offset / max;
    }

    final = pixels;

    if (pixels == 0 && updated > 0) {
        cells[0] = 1;
        final = 1;
    } else {
        for (cell = 0; cell < cellNum; cell++) {
            if (pixels >= 8) {
                cells[cell] = 8;
                pixels -= 8;
            } else {
                cells[cell] = pixels;
                break;
            }
        }
    }

    return final;
}

static u32 VisibleWildHud_CalcGaugeFill(s32 curVal, s32 diff, s32 maxVal, u8 gaugeSize)
{
    u8 gaugeSizePixels = gaugeSize * 8; // gauges have 8 pixels per "square" of fill
    s32 newVal = curVal - diff;

    if (newVal < 0) {
        newVal = 0;
    } else if (newVal > maxVal) {
        newVal = maxVal;
    }

    s8 curPixels = curVal * gaugeSizePixels / maxVal;
    s8 newPixels = newVal * gaugeSizePixels / maxVal;

    return abs(curPixels - newPixels);
}

static const u8 *VisibleWildHud_GetPartsTile(int part)
{
    return &sHealthBoxPartsBitmap[part * TILE_SIZE_4BPP];
}

// ---------------------------------------------------------------------------
// Tile drawing. Adapted from src/battle/healthbox.c (DrawBattlerName :1124,
// DrawLevelText :1170, DrawLevelNumber :1198, DrawCurrentHP :1239,
// DrawMaxHP :1256, DrawGauge :1406), with the healthbox pointer replaced
// by the HUD box and the BattleSystem access replaced by the HUD's stored
// BattleContext / special-chars context. The VRAM write path is the same:
// sprite image proxy + G2_GetOBJCharPtr() + the transfer-table offsets.
// ---------------------------------------------------------------------------
static void VisibleWildHud_DrawBattlerName(VisibleWildHud *hud, VisibleWildHudBox *box)
{
    // A stack BgConfig whose only used field is heapID: Window_AddToTopLeftCorner
    // allocates the scratch pixels from bgConfig->heapID and never touches
    // the BG hardware, so this Window is a pure CPU-side scratch buffer on
    // HEAP_ID_BATTLE (the field's BgConfig is not needed).
    BgConfig bgConfig;
    Window window;
    NNSG2dImageProxy *imgProxy;
    u8 *buf;
    u8 *hiHalf;
    u8 *loHalf;
    void *vram;

    String *nickname = String_Init(MON_NAME_LEN + 1, HEAP_ID_BATTLE);
    // battleMons[i].nickname is the display name: a custom nickname, or
    // the species name when the Pokemon was never nicknamed (wild Pokemon
    // included). Using it directly is the correct display name; a
    // MessageLoader species-name lookup would ignore custom nicknames.
    String_CopyChars(nickname, hud->battleCtx->battleMons[box->battler].nickname);

    MI_CpuClear8(&bgConfig, sizeof(BgConfig));
    bgConfig.heapID = HEAP_ID_BATTLE;

    Window_AddToTopLeftCorner(&bgConfig, &window, HEALTHBOX_NAME_BLOCK_COUNT_X, HEALTHBOX_NAME_BLOCK_COUNT_Y, HEALTHBOX_NAME_WINDOW_OFFSET, HEALTHBOX_NAME_BACKGROUND_COLOR);
    Text_AddPrinterWithParamsColorAndSpacing(&window, FONT_SYSTEM, nickname, 0, 0, TEXT_SPEED_NO_TRANSFER, HEALTHBOX_NAME_TEXT_COLOR, 0, 0, NULL);
    buf = window.pixels;

    vram = G2_GetOBJCharPtr();
    imgProxy = Sprite_GetImageProxy(box->managedSprite->sprite);
    hiHalf = buf;
    loHalf = &buf[HEALTHBOX_NAME_BLOCK_COUNT_X * HEALTHBOX_WINDOW_BLOCK_SIZE];

    MI_CpuCopy16(hiHalf,
        VRAM_TRANSFER_DST(vram, sBattlerNameVRAMTransfer, box->type, 0, imgProxy),
        sBattlerNameVRAMTransfer[box->type][0].size);
    MI_CpuCopy16(loHalf,
        VRAM_TRANSFER_DST(vram, sBattlerNameVRAMTransfer, box->type, 1, imgProxy),
        sBattlerNameVRAMTransfer[box->type][1].size);
    MI_CpuCopy16(&hiHalf[sBattlerNameVRAMTransfer[box->type][0].size],
        VRAM_TRANSFER_DST(vram, sBattlerNameVRAMTransfer, box->type, 2, imgProxy),
        sBattlerNameVRAMTransfer[box->type][2].size);
    MI_CpuCopy16(&loHalf[sBattlerNameVRAMTransfer[box->type][1].size],
        VRAM_TRANSFER_DST(vram, sBattlerNameVRAMTransfer, box->type, 3, imgProxy),
        sBattlerNameVRAMTransfer[box->type][3].size);

    Window_Remove(&window);
    String_Free(nickname);
}

static void VisibleWildHud_DrawLevelText(VisibleWildHud *hud, VisibleWildHudBox *box)
{
    NNSG2dImageProxy *imgProxy;
    const u8 *tileNum1;
    const u8 *tileNum2;
    int part1, part2;
    void *objCharPtr;
    u8 gender = hud->battleCtx->battleMons[box->battler].gender;

    if (gender == GENDER_MALE) {
        part1 = HEALTHBOX_PART_LEVEL_MALE_BOTTOM_0;
        part2 = HEALTHBOX_PART_LEVEL_MALE_TOP_0;
    } else if (gender == GENDER_FEMALE) {
        part1 = HEALTHBOX_PART_LEVEL_FEMALE_BOTTOM_0;
        part2 = HEALTHBOX_PART_LEVEL_FEMALE_TOP_0;
    } else {
        part1 = HEALTHBOX_PART_LEVEL_GENDERLESS_BOTTOM_0;
        part2 = HEALTHBOX_PART_LEVEL_GENDERLESS_TOP_0;
    }

    tileNum1 = VisibleWildHud_GetPartsTile(part1);
    tileNum2 = VisibleWildHud_GetPartsTile(part2);

    objCharPtr = G2_GetOBJCharPtr();
    imgProxy = Sprite_GetImageProxy(box->managedSprite->sprite);

    MI_CpuCopy16(tileNum2, (void *)((u32)objCharPtr + sLevelIconVRAMTransfer[box->type][0].pos + imgProxy->vramLocation.baseAddrOfVram[NNS_G2D_VRAM_TYPE_2DMAIN]), sLevelIconVRAMTransfer[box->type][0].size);
    MI_CpuCopy16(tileNum1, (void *)((u32)objCharPtr + sLevelIconVRAMTransfer[box->type][1].pos + imgProxy->vramLocation.baseAddrOfVram[NNS_G2D_VRAM_TYPE_2DMAIN]), sLevelIconVRAMTransfer[box->type][1].size);
}

static void VisibleWildHud_DrawLevelNumber(VisibleWildHud *hud, VisibleWildHudBox *box)
{
    NNSG2dImageProxy *imgProxy;
    int byteIdx, tileOffset, srcOffset;
    int size = 3 * HEALTHBOX_WINDOW_BLOCK_SIZE;
    u8 *levelTextBuf = Heap_Alloc(HEAP_ID_BATTLE, size);
    u8 *tileWorkBuf = Heap_Alloc(HEAP_ID_BATTLE, size * 2);
    u8 *bottomBlock;
    void *objCharPtr;

    MI_CpuFill8(levelTextBuf, 0xf | (0xf << 4), size);
    FontSpecialChars_DrawBattleScreenText(hud->specialChars, hud->battleCtx->battleMons[box->battler].level, 3, PADDING_MODE_NONE, levelTextBuf);

    objCharPtr = G2_GetOBJCharPtr();
    imgProxy = Sprite_GetImageProxy(box->managedSprite->sprite);

    MI_CpuCopy16((void *)((u32)objCharPtr + sLevelNumberVRAMTransfer[box->type][0].pos + imgProxy->vramLocation.baseAddrOfVram[NNS_G2D_VRAM_TYPE_2DMAIN]), tileWorkBuf, sLevelNumberVRAMTransfer[box->type][0].size);
    MI_CpuCopy16((void *)((u32)objCharPtr + sLevelNumberVRAMTransfer[box->type][1].pos + imgProxy->vramLocation.baseAddrOfVram[NNS_G2D_VRAM_TYPE_2DMAIN]), &tileWorkBuf[size], sLevelNumberVRAMTransfer[box->type][1].size);

    srcOffset = 0;

    for (tileOffset = 0; tileOffset < size; tileOffset += 32) {
        for (byteIdx = 0; byteIdx < 16; byteIdx++) {
            tileWorkBuf[tileOffset + 16 + byteIdx] = levelTextBuf[srcOffset];
            tileWorkBuf[tileOffset + byteIdx + size] = levelTextBuf[srcOffset + 16];
            srcOffset++;
        }

        srcOffset += 16;
    }

    bottomBlock = &tileWorkBuf[size];

    MI_CpuCopy16(tileWorkBuf, (void *)((u32)objCharPtr + sLevelNumberVRAMTransfer[box->type][0].pos + imgProxy->vramLocation.baseAddrOfVram[NNS_G2D_VRAM_TYPE_2DMAIN]), sLevelNumberVRAMTransfer[box->type][0].size);
    MI_CpuCopy16(bottomBlock, (void *)((u32)objCharPtr + sLevelNumberVRAMTransfer[box->type][1].pos + imgProxy->vramLocation.baseAddrOfVram[NNS_G2D_VRAM_TYPE_2DMAIN]), sLevelNumberVRAMTransfer[box->type][1].size);

    Heap_Free(levelTextBuf);
    Heap_Free(tileWorkBuf);
}

static void VisibleWildHud_DrawCurrentHP(VisibleWildHud *hud, VisibleWildHudBox *box, u32 hp)
{
    u8 *currHPTextBuf = Heap_Alloc(HEAP_ID_BATTLE, 3 * HEALTHBOX_WINDOW_BLOCK_SIZE);
    NNSG2dImageProxy *imgProxy;
    void *objCharPtr;

    MI_CpuFill8(currHPTextBuf, 0xf | (0xf << 4), 3 * HEALTHBOX_WINDOW_BLOCK_SIZE);
    FontSpecialChars_DrawBattleScreenText(hud->specialChars, hp, 3, PADDING_MODE_SPACES, currHPTextBuf);

    objCharPtr = G2_GetOBJCharPtr();
    imgProxy = Sprite_GetImageProxy(box->managedSprite->sprite);

    MI_CpuCopy16(currHPTextBuf, (void *)((u32)objCharPtr + sCurrentHPNumberVRAMTransfer[box->type][0].pos + imgProxy->vramLocation.baseAddrOfVram[NNS_G2D_VRAM_TYPE_2DMAIN]), sCurrentHPNumberVRAMTransfer[box->type][0].size);
    MI_CpuCopy16(&currHPTextBuf[sCurrentHPNumberVRAMTransfer[box->type][0].size], (void *)((u32)objCharPtr + sCurrentHPNumberVRAMTransfer[box->type][1].pos + imgProxy->vramLocation.baseAddrOfVram[NNS_G2D_VRAM_TYPE_2DMAIN]), sCurrentHPNumberVRAMTransfer[box->type][1].size);

    Heap_Free(currHPTextBuf);
}

static void VisibleWildHud_DrawMaxHP(VisibleWildHud *hud, VisibleWildHudBox *box)
{
    u8 *maxHPTextBuf = Heap_Alloc(HEAP_ID_BATTLE, 3 * HEALTHBOX_WINDOW_BLOCK_SIZE);
    NNSG2dImageProxy *imgProxy;
    void *objCharPtr;

    MI_CpuFill8(maxHPTextBuf, 0xf | (0xf << 4), 3 * HEALTHBOX_WINDOW_BLOCK_SIZE);
    FontSpecialChars_DrawBattleScreenText(hud->specialChars, box->maxHP, 3, PADDING_MODE_NONE, maxHPTextBuf);

    objCharPtr = G2_GetOBJCharPtr();
    imgProxy = Sprite_GetImageProxy(box->managedSprite->sprite);

    MI_CpuCopy16(maxHPTextBuf, (void *)((u32)objCharPtr + sMaxHPNumberVRAMTransfer[box->type].pos + imgProxy->vramLocation.baseAddrOfVram[NNS_G2D_VRAM_TYPE_2DMAIN]), sMaxHPNumberVRAMTransfer[box->type].size);

    Heap_Free(maxHPTextBuf);
}

// Draw the HP bar for one box from the animated hpTemp. Advances the
// animation (UpdateGauge) then fills the bar cells (FillCells), matching
// HealthBox_DrawGauge + DrawGauge in the battle overlay.
static s32 VisibleWildHud_DrawGauge(VisibleWildHud *hud, VisibleWildHudBox *box)
{
    u8 cells[HEALTHBOX_HP_CELL_COUNT];
    u8 part;
    u8 pixels;
    const u8 *tileNum;
    void *objCharPtr = G2_GetOBJCharPtr();
    NNSG2dImageProxy *imgProxy = Sprite_GetImageProxy(box->managedSprite->sprite);
    int numBlocks;
    int i;
    s32 result;

    result = VisibleWildHud_UpdateGauge(box->maxHP, box->curHP, box->damage, &box->hpTemp, HEALTHBOX_HP_CELL_COUNT, 1);

    pixels = VisibleWildHud_FillCells(box->maxHP, box->curHP, box->damage, &box->hpTemp, cells, HEALTHBOX_HP_CELL_COUNT);

    {
        int barColor = App_BarColor(pixels, 8 * HEALTHBOX_HP_CELL_COUNT);

        switch (barColor) {
        case BARCOLOR_GREEN:
            part = HEALTHBOX_PART_HP_GREEN_FILL_0;
            break;
        case BARCOLOR_YELLOW:
            part = HEALTHBOX_PART_HP_YELLOW_FILL_0;
            break;
        case BARCOLOR_RED:
        default:
            part = HEALTHBOX_PART_HP_RED_FILL_0;
            break;
        }
    }

    tileNum = VisibleWildHud_GetPartsTile(part);
    numBlocks = sHPGaugeVRAMTransfer[box->type][0].size / HEALTHBOX_WINDOW_BLOCK_SIZE;

    for (i = 0; i < HEALTHBOX_HP_CELL_COUNT; i++) {
        if (i < numBlocks) {
            MI_CpuCopy16(tileNum + (cells[i] << 5), (void *)((u32)objCharPtr + sHPGaugeVRAMTransfer[box->type][0].pos + (i * HEALTHBOX_WINDOW_BLOCK_SIZE) + imgProxy->vramLocation.baseAddrOfVram[NNS_G2D_VRAM_TYPE_2DMAIN]), HEALTHBOX_WINDOW_BLOCK_SIZE);
        } else {
            MI_CpuCopy16(tileNum + (cells[i] << 5), (void *)((u32)objCharPtr + sHPGaugeVRAMTransfer[box->type][1].pos + ((i - numBlocks) * HEALTHBOX_WINDOW_BLOCK_SIZE) + imgProxy->vramLocation.baseAddrOfVram[NNS_G2D_VRAM_TYPE_2DMAIN]), HEALTHBOX_WINDOW_BLOCK_SIZE);
        }
    }

    (void)hud;
    return result;
}

// Per-frame update for one box. The ONLY redraw trigger is curHP change
// polling on battleMons[battler].curHP; there is no IO-opcode trigger.
// When curHP changes, the damage is latched and the gauge animates toward
// the new HP (UpdateGauge), redrawing the bar and (player only) the HP
// digits each frame until the animation finishes.
static void VisibleWildHudBox_Update(VisibleWildHud *hud, VisibleWildHudBox *box)
{
    s32 targetHP = hud->battleCtx->battleMons[box->battler].curHP;
    s32 currentTarget = box->curHP - box->damage;

    if (targetHP != currentTarget) {
        box->damage = box->curHP - targetHP;
    }

    if (box->damage != 0) {
        s32 result = VisibleWildHud_DrawGauge(hud, box);

        if (result == -1) {
            // Animation finished; hpTemp is already at the target, and
            // the bar was drawn at the target by this DrawGauge call.
            // Finalise the cached HP and refresh the HP digits.
            box->curHP -= box->damage;
            box->damage = 0;

            if (box->type == VISIBLE_WILD_HUD_TYPE_PLAYER_SOLO) {
                VisibleWildHud_DrawCurrentHP(hud, box, box->curHP);
            }
        } else if (box->type == VISIBLE_WILD_HUD_TYPE_PLAYER_SOLO) {
            VisibleWildHud_DrawCurrentHP(hud, box, result);
        }
    }
}

VisibleWildHud *VisibleWildHud_New(BattleSystem *battleSys)
{
    VisibleWildHud *hud;
    NARC *narc;
    SpriteResourceCapacities capacities;
    SpriteTemplate template;
    BattleContext *battleCtx;

    GF_ASSERT(battleSys != NULL);
    GF_ASSERT(battleSys->battleCtx != NULL);

    battleCtx = battleSys->battleCtx;

    hud = Heap_Alloc(HEAP_ID_BATTLE, sizeof(VisibleWildHud));
    MI_CpuClear8(hud, sizeof(VisibleWildHud));
    hud->battleCtx = battleCtx;

    // One shared special-chars context for the level and HP digits, the
    // same values the battle uses (battle_main.c:529). The battle's
    // specialCharsLevel and specialCharsHP are the same context.
    hud->specialChars = FontSpecialChars_Init(14, 2, 15, HEAP_ID_BATTLE);
    GF_ASSERT(hud->specialChars != NULL);

    // Dedicated SpriteList on the field's main OAM manager
    // (NNS_G2D_VRAM_TYPE_2DMAIN, GX_VRAM_OBJ_32_FG), following the
    // sprite_resource_manager.c pattern. RenderOam_InitSurface only
    // registers a new render surface on the shared OAM manager; it does
    // not reset the field's existing OAM entries.
    MI_CpuClear8(&capacities, sizeof(capacities));
    capacities.asStruct.charCapacity = 2 + VISIBLE_WILD_HUD_MAX_BALL_TYPES; // player + enemy NCGR + up to 4 ball NCGRs (Phase D)
    capacities.asStruct.plttCapacity = 1 + VISIBLE_WILD_HUD_MAX_BALL_TYPES; // shared main palette (20006) + up to 4 ball palettes (Phase D)
    capacities.asStruct.cellCapacity = 2 + VISIBLE_WILD_HUD_MAX_BALL_TYPES; // tall + short NCER + up to 4 ball NCERs (Phase D)
    capacities.asStruct.animCapacity = 2 + VISIBLE_WILD_HUD_MAX_BALL_TYPES; // the two single-frame NANRs + up to 4 ball NANRs (Phase D)
    capacities.asStruct.mcellCapacity = 0;
    capacities.asStruct.manimCapacity = 0;
    SpriteResourceManager_SetCapacities(&hud->spriteManager, &capacities, VISIBLE_WILD_HUD_MAX_SPRITES, HEAP_ID_BATTLE);

    // Load the healthbox graphics from NARC_INDEX_BATTLE__GRAPHIC__PL_BATT_OBJ.
    // The resource IDs are the NARC member indices (from the .naix), except
    // the palette, which uses the hardcoded HEALTHBOX_MAIN_PALETTE_RESID
    // (20006), exactly as HealthBox_LoadResources does.
    narc = NARC_ctor(NARC_INDEX_BATTLE__GRAPHIC__PL_BATT_OBJ, HEAP_ID_BATTLE);
    GF_ASSERT(narc != NULL);

    SpriteResourceManager_LoadTiles(&hud->spriteManager, narc, healthbox_player_singles_NCGR_lz, TRUE, NNS_G2D_VRAM_TYPE_2DMAIN, healthbox_player_singles_NCGR_lz);
    SpriteResourceManager_LoadTiles(&hud->spriteManager, narc, healthbox_enemy_NCGR_lz, TRUE, NNS_G2D_VRAM_TYPE_2DMAIN, healthbox_enemy_NCGR_lz);
    SpriteResourceManager_LoadPalette(&hud->spriteManager, narc, healthbox_primary_NCLR, FALSE, 0, NNS_G2D_VRAM_TYPE_2DMAIN, HEALTHBOX_MAIN_PALETTE_RESID);
    SpriteResourceManager_LoadCell(&hud->spriteManager, narc, healthbox_tall_cell_NCER_lz, TRUE, healthbox_tall_cell_NCER_lz);
    SpriteResourceManager_LoadCell(&hud->spriteManager, narc, healthbox_short_cell_NCER_lz, TRUE, healthbox_short_cell_NCER_lz);
    SpriteResourceManager_LoadAnimation(&hud->spriteManager, narc, misc_single_frame_anim_NANR_lz_6, TRUE, misc_single_frame_anim_NANR_lz_6);
    SpriteResourceManager_LoadAnimation(&hud->spriteManager, narc, misc_single_frame_anim_NANR_lz_5, TRUE, misc_single_frame_anim_NANR_lz_5);

    NARC_dtor(narc);

    // Player healthbox (tall cell, PLAYER_SOLO template). The template
    // values mirror sHealthBoxTemplate_SoloPlayer (healthbox.c:418); only
    // x/y are the adjusted on-map anchors.
    MI_CpuClear8(&template, sizeof(template));
    template.x = VISIBLE_WILD_HUD_PLAYER_X;
    template.y = VISIBLE_WILD_HUD_PLAYER_Y;
    template.z = 0;
    template.animIdx = 0;
    template.priority = 23;
    template.plttIdx = 0;
    template.vramType = NNS_G2D_VRAM_TYPE_2DMAIN;
    template.resources[SPRITE_RESOURCE_CHAR] = healthbox_player_singles_NCGR_lz;
    template.resources[SPRITE_RESOURCE_PLTT] = HEALTHBOX_MAIN_PALETTE_RESID;
    template.resources[SPRITE_RESOURCE_CELL] = healthbox_tall_cell_NCER_lz;
    template.resources[SPRITE_RESOURCE_ANIM] = misc_single_frame_anim_NANR_lz_6;
    template.resources[SPRITE_RESOURCE_MULTI_CELL] = SPRITE_RESOURCE_NONE;
    template.resources[SPRITE_RESOURCE_MULTI_ANIM] = SPRITE_RESOURCE_NONE;
    template.bgPriority = 0;
    template.vramTransfer = FALSE;

    hud->playerBox.managedSprite = SpriteResourceManager_CreateManagedSprite(&hud->spriteManager, &template);
    GF_ASSERT(hud->playerBox.managedSprite != NULL);
    GF_ASSERT(hud->playerBox.managedSprite->sprite != NULL);
    hud->playerBox.type = VISIBLE_WILD_HUD_TYPE_PLAYER_SOLO;
    hud->playerBox.battler = BATTLER_PLAYER_1;
    hud->playerBox.curHP = battleCtx->battleMons[BATTLER_PLAYER_1].curHP;
    hud->playerBox.maxHP = battleCtx->battleMons[BATTLER_PLAYER_1].maxHP;
    hud->playerBox.hpTemp = S32_MIN;
    hud->playerBox.damage = 0;

    // Enemy healthbox (short cell, ENEMY_SOLO template). Mirrors
    // sHealthBoxTemplate_SoloEnemy (healthbox.c:438); only x/y are the
    // adjusted on-map anchors.
    MI_CpuClear8(&template, sizeof(template));
    template.x = VISIBLE_WILD_HUD_ENEMY_X;
    template.y = VISIBLE_WILD_HUD_ENEMY_Y;
    template.z = 0;
    template.animIdx = 0;
    template.priority = 24;
    template.plttIdx = 0;
    template.vramType = NNS_G2D_VRAM_TYPE_2DMAIN;
    template.resources[SPRITE_RESOURCE_CHAR] = healthbox_enemy_NCGR_lz;
    template.resources[SPRITE_RESOURCE_PLTT] = HEALTHBOX_MAIN_PALETTE_RESID;
    template.resources[SPRITE_RESOURCE_CELL] = healthbox_short_cell_NCER_lz;
    template.resources[SPRITE_RESOURCE_ANIM] = misc_single_frame_anim_NANR_lz_5;
    template.resources[SPRITE_RESOURCE_MULTI_CELL] = SPRITE_RESOURCE_NONE;
    template.resources[SPRITE_RESOURCE_MULTI_ANIM] = SPRITE_RESOURCE_NONE;
    template.bgPriority = 0;
    template.vramTransfer = FALSE;

    hud->enemyBox.managedSprite = SpriteResourceManager_CreateManagedSprite(&hud->spriteManager, &template);
    GF_ASSERT(hud->enemyBox.managedSprite != NULL);
    GF_ASSERT(hud->enemyBox.managedSprite->sprite != NULL);
    hud->enemyBox.type = VISIBLE_WILD_HUD_TYPE_ENEMY_SOLO;
    hud->enemyBox.battler = BATTLER_ENEMY_1;
    hud->enemyBox.curHP = battleCtx->battleMons[BATTLER_ENEMY_1].curHP;
    hud->enemyBox.maxHP = battleCtx->battleMons[BATTLER_ENEMY_1].maxHP;
    hud->enemyBox.hpTemp = S32_MIN;
    hud->enemyBox.damage = 0;

    // Initial text + gauge draw (once on spawn). The HP digits and the
    // Exp gauge are not drawn for the enemy (vanilla shows no HP numbers
    // on the enemy solo box); the Exp gauge is Step 5 (data-only Exp).
    // Status and caught icons are skipped in Step 3 v1.
    VisibleWildHud_DrawBattlerName(hud, &hud->playerBox);
    VisibleWildHud_DrawLevelText(hud, &hud->playerBox);
    VisibleWildHud_DrawLevelNumber(hud, &hud->playerBox);
    VisibleWildHud_DrawGauge(hud, &hud->playerBox);
    VisibleWildHud_DrawCurrentHP(hud, &hud->playerBox, hud->playerBox.curHP);
    VisibleWildHud_DrawMaxHP(hud, &hud->playerBox);

    VisibleWildHud_DrawBattlerName(hud, &hud->enemyBox);
    VisibleWildHud_DrawLevelText(hud, &hud->enemyBox);
    VisibleWildHud_DrawLevelNumber(hud, &hud->enemyBox);
    VisibleWildHud_DrawGauge(hud, &hud->enemyBox);

    // Keep CalcGaugeFill referenced: it is the Exp-gauge fill math, used
    // by Step 5's data-only Exp award. Replicated here per the Step 3 spec.
    (void)VisibleWildHud_CalcGaugeFill;

    return hud;
}

void VisibleWildHud_Update(VisibleWildHud *hud)
{
    if (hud == NULL) {
        return;
    }

    SpriteList_Update(hud->spriteManager.spriteList);
    VisibleWildHudBox_Update(hud, &hud->playerBox);
    VisibleWildHudBox_Update(hud, &hud->enemyBox);
}

// Phase D: destroy the ball ManagedSprite (remove it from the
// SpriteList and free its container). The tile/palette/cell/anim
// resources stay in the SpriteResourceManager and are freed by Cleanup
// in VisibleWildHud_Delete; this only removes the sprite object, so a
// later throw of the same ball type reuses the loaded resources.
static void VisibleWildHud_DeleteBallSprite(VisibleWildHud *hud)
{
    ManagedSprite *ballSprite = hud->ballSprite;

    if (ballSprite == NULL) {
        return;
    }

    if (ballSprite->sprite != NULL) {
        Sprite_Delete(ballSprite->sprite);
    }

    if (ballSprite->resourceHeaderList != NULL) {
        Heap_Free(ballSprite->resourceHeaderList->headers);
        Heap_Free(ballSprite->resourceHeaderList);
    }

    Heap_Free(ballSprite);
    hud->ballSprite = NULL;
    hud->ballSpriteItem = ITEM_NONE;
}

void VisibleWildHud_LoadBall(VisibleWildHud *hud, u16 ballItem)
{
    int i;
    int ballRow;
    u16 effectiveItem;
    NARC *narc;
    SpriteTemplate template;

    if (hud == NULL) {
        return;
    }

    // Already the right ball: nothing to load or rebuild.
    if (hud->ballSprite != NULL && hud->ballSpriteItem == ballItem) {
        return;
    }

    // A different ball is up: remove its sprite (the resources stay
    // loaded in the manager until Cleanup).
    if (hud->ballSprite != NULL) {
        VisibleWildHud_DeleteBallSprite(hud);
    }

    // Resolve the ball's graphics row. The row index is
    // ballItem - ITEM_MASTER_BALL (ov12_02235E94); clamp out-of-range
    // items to the Poke Ball row so a bad item can never index off the
    // table.
    ballRow = (int)ballItem - (int)ITEM_MASTER_BALL;
    if (ballRow < 0 || ballRow >= (int)NELEMS(sVisibleWildHudBallThrowGraphics)) {
        ballRow = (int)ITEM_POKE_BALL - (int)ITEM_MASTER_BALL;
    }

    effectiveItem = ballItem;

    // Load this ball type's resources if they are not already loaded.
    // Loading the same resource id twice GF_ASSERTs (LoadTiles checks
    // IsIDUnused), so the loaded list is the guard. If the manager is
    // already holding the maximum distinct ball types, reuse the first
    // loaded ball's graphics instead of loading a fifth set (the ball
    // looks like a different type, but the throw never crashes).
    for (i = 0; i < hud->ballLoadedCount; i++) {
        if (hud->ballLoadedItems[i] == ballItem) {
            break;
        }
    }

    if (i >= hud->ballLoadedCount) {
        if (hud->ballLoadedCount >= VISIBLE_WILD_HUD_MAX_BALL_TYPES) {
            effectiveItem = hud->ballLoadedItems[0];
            ballRow = (int)effectiveItem - (int)ITEM_MASTER_BALL;
        } else {
            narc = NARC_ctor(NARC_INDEX_BATTLE__GRAPHIC__PL_BATT_OBJ, HEAP_ID_BATTLE);
            GF_ASSERT(narc != NULL);

            SpriteResourceManager_LoadTiles(&hud->spriteManager, narc, sVisibleWildHudBallThrowGraphics[ballRow][0], TRUE, NNS_G2D_VRAM_TYPE_2DMAIN, sVisibleWildHudBallThrowGraphics[ballRow][0]);
            SpriteResourceManager_LoadPalette(&hud->spriteManager, narc, sVisibleWildHudBallThrowGraphics[ballRow][1], FALSE, 0, NNS_G2D_VRAM_TYPE_2DMAIN, sVisibleWildHudBallThrowGraphics[ballRow][1]);
            SpriteResourceManager_LoadCell(&hud->spriteManager, narc, sVisibleWildHudBallThrowGraphics[ballRow][2], TRUE, sVisibleWildHudBallThrowGraphics[ballRow][2]);
            SpriteResourceManager_LoadAnimation(&hud->spriteManager, narc, sVisibleWildHudBallThrowGraphics[ballRow][3], TRUE, sVisibleWildHudBallThrowGraphics[ballRow][3]);

            NARC_dtor(narc);

            hud->ballLoadedItems[hud->ballLoadedCount++] = ballItem;
        }
    }

    // Create the ball sprite at the player's screen position (the throw
    // start); the driver moves it along the arc. The 16x16 cell is
    // centre-anchored, so the position is the ball's centre. Priority 25
    // renders it above both healthboxes (23/24). The animation is held
    // on the first frame (the closed ball) so the throw is a static
    // ball arcing to the wild, not a cycling animation.
    MI_CpuClear8(&template, sizeof(template));
    template.x = 128;
    template.y = 96;
    template.z = 0;
    template.animIdx = 0;
    template.priority = 25;
    template.plttIdx = 0;
    template.vramType = NNS_G2D_VRAM_TYPE_2DMAIN;
    template.resources[SPRITE_RESOURCE_CHAR] = sVisibleWildHudBallThrowGraphics[ballRow][0];
    template.resources[SPRITE_RESOURCE_PLTT] = sVisibleWildHudBallThrowGraphics[ballRow][1];
    template.resources[SPRITE_RESOURCE_CELL] = sVisibleWildHudBallThrowGraphics[ballRow][2];
    template.resources[SPRITE_RESOURCE_ANIM] = sVisibleWildHudBallThrowGraphics[ballRow][3];
    template.resources[SPRITE_RESOURCE_MULTI_CELL] = SPRITE_RESOURCE_NONE;
    template.resources[SPRITE_RESOURCE_MULTI_ANIM] = SPRITE_RESOURCE_NONE;
    template.bgPriority = 0;
    template.vramTransfer = FALSE;

    hud->ballSprite = SpriteResourceManager_CreateManagedSprite(&hud->spriteManager, &template);
    GF_ASSERT(hud->ballSprite != NULL);
    GF_ASSERT(hud->ballSprite->sprite != NULL);
    hud->ballSpriteItem = effectiveItem;

    Sprite_SetAnimateFlag(hud->ballSprite->sprite, FALSE);
    Sprite_SetDrawFlag(hud->ballSprite->sprite, FALSE);
}

void VisibleWildHud_SetBallPos(VisibleWildHud *hud, int x, int y)
{
    VecFx32 pos;

    if (hud == NULL || hud->ballSprite == NULL || hud->ballSprite->sprite == NULL) {
        return;
    }

    // The sprite position is a fixed-point VecFx32 (FX32_ONE = 1 pixel).
    pos.x = x * FX32_ONE;
    pos.y = y * FX32_ONE;
    pos.z = 0;
    Sprite_SetPosition(hud->ballSprite->sprite, &pos);
}

void VisibleWildHud_ShowBall(VisibleWildHud *hud)
{
    if (hud == NULL || hud->ballSprite == NULL || hud->ballSprite->sprite == NULL) {
        return;
    }

    Sprite_SetDrawFlag(hud->ballSprite->sprite, TRUE);
}

void VisibleWildHud_HideBall(VisibleWildHud *hud)
{
    if (hud == NULL || hud->ballSprite == NULL || hud->ballSprite->sprite == NULL) {
        return;
    }

    Sprite_SetDrawFlag(hud->ballSprite->sprite, FALSE);
}

void VisibleWildHud_UnloadBall(VisibleWildHud *hud)
{
    if (hud == NULL) {
        return;
    }

    VisibleWildHud_DeleteBallSprite(hud);
}

void VisibleWildHud_Delete(VisibleWildHud *hud)
{
    ManagedSprite *playerSprite;
    ManagedSprite *enemySprite;

    if (hud == NULL) {
        return;
    }

    // Phase D: destroy the ball sprite first (Sprite_Delete removes it
    // from the SpriteList, so the later SpriteList_Delete cannot
    // double-free). Its tile/palette/cell/anim resources are freed by
    // Cleanup below, with the healthbox resources.
    VisibleWildHud_DeleteBallSprite(hud);

    // 1. Destroy both HUD Sprite objects. Sprite_Delete removes each from
    // the SpriteList, so the later SpriteList_Delete cannot double-free.
    playerSprite = hud->playerBox.managedSprite;
    enemySprite = hud->enemyBox.managedSprite;

    if (playerSprite != NULL && playerSprite->sprite != NULL) {
        Sprite_Delete(playerSprite->sprite);
    }

    if (enemySprite != NULL && enemySprite->sprite != NULL) {
        Sprite_Delete(enemySprite->sprite);
    }

    // Free the ManagedSprite containers and their resource-header lists.
    // The resource objects themselves are owned by the resource manager
    // and are freed by Cleanup below.
    if (playerSprite != NULL) {
        if (playerSprite->resourceHeaderList != NULL) {
            Heap_Free(playerSprite->resourceHeaderList->headers);
            Heap_Free(playerSprite->resourceHeaderList);
        }

        Heap_Free(playerSprite);
    }

    if (enemySprite != NULL) {
        if (enemySprite->resourceHeaderList != NULL) {
            Heap_Free(enemySprite->resourceHeaderList->headers);
            Heap_Free(enemySprite->resourceHeaderList);
        }

        Heap_Free(enemySprite);
    }

    // 2. Delete the SpriteList and reset the transfer lists, then free the
    // NARC/cell/character resource buffers (SpriteResourceManager_Cleanup
    // does all three: SpriteList_Delete, ResetChar/PlttTransferList, and
    // SpriteResourceList/Collection_Delete for every resource type).
    SpriteResourceManager_Cleanup(&hud->spriteManager);

    // 3. Free the special-chars context and the HUD struct. The battle
    // heap (and the battle overlay) are destroyed by the caller after this
    // returns, so any allocation left on HEAP_ID_BATTLE is reclaimed there.
    if (hud->specialChars != NULL) {
        FontSpecialChars_Free(hud->specialChars);
    }

    Heap_Free(hud);
}
