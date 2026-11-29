// visible_wild_menu.c
//
// On-map fight menu for headless visible-wild battles (Phase C Step 4).
// Draws the FIGHT / BAG / POKEMON / RUN action menu and the 4-move select
// menu on the bottom (touch) screen and reads the player's choice by touch
// (first) or D-pad (fallback). The battle VM is paused at
// BATTLE_CONTROL_COMMAND_SELECTION_INPUT while the menu waits; the driver
// resumes it (CALC_TURN_ORDER) once the menu returns a choice.
//
// SUB-SCREEN STATE
// --------------
// The Poketch is shut down before the battle (FieldTask_WildEncounter
// State 0 calls FieldSystem_EndBottomScreen; State 1 polls
// FieldSystem_IsBottomScreenDone). PoketchUnavailableScreen_Exit freed
// SUB_0's tilemap buffer, and Window_Add returns silently when the tilemap
// buffer is NULL (bg_window.c:1619-1623), so the menu MUST call
// Bg_InitFromTemplate(BG_LAYER_SUB_0) before the first Window_Add.
// The template re-uses the poketch_unavailable SUB_0 values (charBase
// 0x00000, screenBase 0x6000): those are the values the live VRAM bank
// configuration (GX_VRAM_SUB_BG_32_H, set by PoketchUnavailableScreen_Init
// and never undone by Exit) is set up for. The Bag's SUB_0 template
// (charBase 0x10000) is NOT used here: it assumes the Bag's own bank setup
// and would point outside the configured 32 KB sub-BG bank H. The window
// tiles live in the character area [0x00000, 0x06000) = 768 tiles; the
// largest menu (action, 650 tiles) fits.
//
// The visible plane is still BG0 only (PoketchUnavailableScreen_Init set
// GXS_SetVisiblePlane(GX_PLANEMASK_BG0)), so once SUB_0 is re-initialized
// the menu displays.
//
// RECT LAYOUT (vanilla, battle_subscreen.c:244-330)
// ------------------------------------------------
// Rect field order is { top, bottom, left, right }; right/bottom are
// exclusive. The action menu is FIGHT on top (y 24..144, full width) and
// the bottom row left-to-right BAG (x 0..80) | RUN (x 88..168) | POKEMON
// (x 176..255). The move menu is Moves 1-4 in a 2x2 grid (y 24..80 and
// 88..144) with BACK across y 152..192. The menu copies these tables (the
// vanilla ones are static in the battle overlay, unreachable from here)
// and uses them for BOTH the touch hit-test and the window placement, so
// the visual buttons and the touch targets always agree.
//
// D-PAD (vanilla, BattleSystem_Cursor_Menu / BattleSystem_MoveCursor)
// ------------------------------------------------
// Cursor moves in a grid (action 3 wide x 2 tall, move 2 wide x 3 tall)
// via the same layout tables the touch code uses. A confirms. B on the
// move menu returns to the action menu. B on the action menu is a
// two-press RUN (first press moves the cursor to RUN, second press runs),
// mirroring vanilla's "B cancels to RUN" behaviour. The touch path is
// checked first, exactly as BattleSystem_MenuInput does.

#include "overlay005/visible_wild_menu.h"

#include <nitro.h>
#include <string.h>

#include "constants/battle.h"
#include "constants/battle/battle_controller.h"
#include "constants/charcode.h"
#include "constants/heap.h"
#include "constants/items.h"
#include "constants/moves.h"

#include "struct_defs/battle_system.h"

#include "battle/battle_context.h"
#include "battle/battle_controller_player.h"
#include "battle/battle_mon.h"
#include "battle/battle_system.h"

#include "bag.h"
#include "bg_window.h"
#include "font.h"
#include "item.h"
#include "message_util.h"
#include "move_table.h"
#include "sound_playback.h"
#include "string_gf.h"
#include "system.h"
#include "text.h"
#include "touch_screen.h"

// ---------------------------------------------------------------------------
// Sub-screen (BG_LAYER_SUB_0) setup
// ---------------------------------------------------------------------------

// 16-color UI palette, loaded into sub-BG palette slot 0.
//   0: sub-screen backdrop (dark navy; also the BG backdrop colour)
//   1: primary text (white)
//   2: button fill (dark slate blue)
//   3: button border (darker blue)
//   4: cursor highlight fill (gold)
//   5: secondary text (light slate; PP)
//   6: zero-PP text (red)
//   7: text shadow (near-black)
//   8-15: unused
static const u16 sVisibleWildMenuPalette[16] = {
    GX_RGB(3, 5, 10), // 0: backdrop
    GX_RGB(31, 31, 31), // 1: primary text
    GX_RGB(18, 22, 28), // 2: button fill
    GX_RGB(10, 13, 20), // 3: button border
    GX_RGB(31, 28, 8), // 4: cursor highlight
    GX_RGB(20, 26, 31), // 5: secondary text
    GX_RGB(31, 8, 8), // 6: zero PP
    GX_RGB(12, 14, 18), // 7: text shadow
    GX_RGB(0, 0, 0),
    GX_RGB(0, 0, 0),
    GX_RGB(0, 0, 0),
    GX_RGB(0, 0, 0),
    GX_RGB(0, 0, 0),
    GX_RGB(0, 0, 0),
    GX_RGB(0, 0, 0),
    GX_RGB(0, 0, 0),
};

#define VISIBLE_WILD_MENU_PALETTE_BACKDROP 0
#define VISIBLE_WILD_MENU_PALETTE_TEXT 1
#define VISIBLE_WILD_MENU_PALETTE_FILL 2
#define VISIBLE_WILD_MENU_PALETTE_BORDER 3
#define VISIBLE_WILD_MENU_PALETTE_CURSOR 4
#define VISIBLE_WILD_MENU_PALETTE_SECONDARY 5
#define VISIBLE_WILD_MENU_PALETTE_ZERO_PP 6
#define VISIBLE_WILD_MENU_PALETTE_SHADOW 7

// SUB_0 template. Values are the poketch_unavailable ones (see the header
// comment above): they match the live VRAM bank configuration. Do NOT
// substitute the Bag's charBase 0x10000 / screenBase 0xf800 here.
static const BgTemplate sVisibleWildMenuSub0Template = {
    .x = 0,
    .y = 0,
    .bufferSize = 0x800,
    .baseTile = 0,
    .screenSize = BG_SCREEN_SIZE_256x256,
    .colorMode = GX_BG_COLORMODE_16,
    .screenBase = GX_BG_SCRBASE_0x6000,
    .charBase = GX_BG_CHARBASE_0x00000,
    .bgExtPltt = GX_BG_EXTPLTT_01,
    .priority = 0,
    .areaOver = 0,
    .mosaic = FALSE,
};

// ---------------------------------------------------------------------------
// Touch rects and D-pad layouts (exact copies of the vanilla tables)
// ---------------------------------------------------------------------------

// sActionMenuTouchRects (battle_subscreen.c:244). Rect 0 FIGHT, 1 BAG,
// 2 POKEMON, 3 RUN; terminator top == 0xFF.
static const TouchScreenRect sVisibleWildMenuActionRects[] = {
    { 0x18, 0x90, 0x0, 0xFF }, // FIGHT
    { 0x90, 0xC0, 0x0, 0x50 }, // BAG
    { 0x90, 0xC0, 0xB0, 0xFF }, // POKEMON
    { 0x98, 0xC0, 0x58, 0xA8 }, // RUN
    { 0xFF, 0x0, 0x0, 0x0 },
};

// sActionMenuButtonResults (battle_subscreen.c:260): PLAYER_INPUT values.
static const int sVisibleWildMenuActionResults[] = {
    PLAYER_INPUT_FIGHT, // 1
    PLAYER_INPUT_ITEM, // 2
    PLAYER_INPUT_PARTY, // 3
    PLAYER_INPUT_RUN, // 4
};

// sMoveSelectMenuTouchRects (battle_subscreen.c:297). Rect 0 BACK,
// 1-4 Moves 1-4; terminator top == 0xFF.
static const TouchScreenRect sVisibleWildMenuMoveRects[] = {
    { 0x98, 0xC0, 0x8, 0xF8 }, // BACK
    { 0x18, 0x50, 0x0, 0x80 }, // Move 1
    { 0x18, 0x50, 0x80, 0xFF }, // Move 2
    { 0x58, 0x90, 0x0, 0x80 }, // Move 3
    { 0x58, 0x90, 0x80, 0xFF }, // Move 4
    { 0xFF, 0x0, 0x0, 0x0 },
};

// sMoveSelectButtonResults (battle_subscreen.c:307): 0xFF = BACK, 1-4 = slot.
static const int sVisibleWildMenuMoveResults[] = {
    0xFF, // BACK
    1, // Move 1
    2, // Move 2
    3, // Move 3
    4, // Move 4
};

// sBattleMenuButtonLayout[2][3] (battle_subscreen.c:333): row 0 is FIGHT
// across all three columns, row 1 is BAG | RUN | POKEMON.
static const u8 sVisibleWildMenuActionLayout[2][3] = {
    { 0x0, 0x0, 0x0 },
    { 0x1, 0x3, 0x2 },
};

// sMoveMenuButtonLayout[3][2] (battle_subscreen.c:340): rows are
// Move 1 | Move 2, Move 3 | Move 4, BACK | BACK.
static const u8 sVisibleWildMenuMoveLayout[3][2] = {
    { 0x1, 0x2 },
    { 0x3, 0x4 },
    { 0x0, 0x0 },
};

// ---------------------------------------------------------------------------
// Button geometry (tile coords, derived from the rects above)
// ---------------------------------------------------------------------------

// The touch rects are pixel-exact; the windows are tile-aligned, so the
// 1 px overhang on the right edge of FIGHT / POKEMON / Move 2 / Move 4
// (rect right 255, window edge 256) is harmless and keeps the visual
// button flush with the screen edge.
typedef struct VisibleWildMenuButtonDef {
    u8 tileLeft;
    u8 tileTop;
    u8 tileWidth;
    u8 tileHeight;
    int buttonIndex; // index into the rect/result tables
} VisibleWildMenuButtonDef;

static const VisibleWildMenuButtonDef sVisibleWildMenuActionButtons[] = {
    { 0, 3, 32, 15, 0 }, // FIGHT:    x 0..256,   y 24..144
    { 0, 18, 10, 6, 1 }, // BAG:      x 0..80,    y 144..192
    { 22, 18, 10, 6, 2 }, // POKEMON:  x 176..256, y 144..192
    { 11, 19, 10, 5, 3 }, // RUN:      x 88..168,  y 152..192
};

static const VisibleWildMenuButtonDef sVisibleWildMenuMoveButtons[] = {
    { 1, 19, 30, 5, 0 }, // BACK:   x 8..248,   y 152..192
    { 0, 3, 16, 7, 1 }, // Move 1: x 0..128,   y 24..80
    { 16, 3, 16, 7, 2 }, // Move 2: x 128..256, y 24..80
    { 0, 11, 16, 7, 3 }, // Move 3: x 0..128,   y 88..144
    { 16, 11, 16, 7, 4 }, // Move 4: x 128..256, y 88..144
};

#define VISIBLE_WILD_MENU_ACTION_BUTTON_COUNT 4
#define VISIBLE_WILD_MENU_MOVE_BUTTON_COUNT 5
#define VISIBLE_WILD_MENU_MAX_BUTTONS 7 // action 4 / move 5 / ball picker 7

// Phase D: Ball Picker. The 15 Ball items in the Poke Ball pocket, in
// item order (the sBallThrowGraphics row order, minus Safari and Park,
// which are not obtainable in the demo). Only Balls with a quantity > 0
// in the bag are shown.
static const u16 sVisibleWildMenuBallItems[] = {
    ITEM_MASTER_BALL, ITEM_ULTRA_BALL, ITEM_GREAT_BALL, ITEM_POKE_BALL,
    ITEM_NET_BALL, ITEM_DIVE_BALL, ITEM_NEST_BALL, ITEM_REPEAT_BALL,
    ITEM_TIMER_BALL, ITEM_LUXURY_BALL, ITEM_PREMIER_BALL, ITEM_DUSK_BALL,
    ITEM_HEAL_BALL, ITEM_QUICK_BALL, ITEM_CHERISH_BALL,
};
#define VISIBLE_WILD_MENU_BALL_ITEM_COUNT 15
#define VISIBLE_WILD_MENU_BALLS_PER_PAGE 4
#define VISIBLE_WILD_MENU_BALL_PICKER_MAX_BALLS 15

// Ball Picker button defs. The 2x2 ball grid reuses the move grid's
// geometry (cells 16x7 tiles at y 24..80 and 88..144); the bottom bar
// (PREV / BACK / NEXT) mirrors the action menu's bottom row
// (y 152..192). buttonIndex: 0-3 = ball cells, 4 = PREV, 5 = BACK,
// 6 = NEXT.
static const VisibleWildMenuButtonDef sVisibleWildMenuBallPickerButtons[] = {
    { 0, 3, 16, 7, 0 }, // Ball cell 0: x 0..128,   y 24..80
    { 16, 3, 16, 7, 1 }, // Ball cell 1: x 128..256, y 24..80
    { 0, 11, 16, 7, 2 }, // Ball cell 2: x 0..128,   y 88..144
    { 16, 11, 16, 7, 3 }, // Ball cell 3: x 128..256, y 88..144
    { 0, 19, 10, 5, 4 }, // PREV: x 0..80,    y 152..192
    { 11, 19, 10, 5, 5 }, // BACK: x 88..168,  y 152..192
    { 22, 19, 10, 5, 6 }, // NEXT: x 176..256, y 152..192
};

// Ball Picker touch rects. Rects 0-3 are the ball cells (the move-grid
// rects), 4 PREV, 5 BACK, 6 NEXT (the action-menu bottom-row rects);
// terminator top == 0xFF.
static const TouchScreenRect sVisibleWildMenuBallPickerRects[] = {
    { 0x18, 0x50, 0x0, 0x80 }, // Ball cell 0
    { 0x18, 0x50, 0x80, 0xFF }, // Ball cell 1
    { 0x58, 0x90, 0x0, 0x80 }, // Ball cell 2
    { 0x58, 0x90, 0x80, 0xFF }, // Ball cell 3
    { 0x98, 0xC0, 0x0, 0x50 }, // PREV
    { 0x98, 0xC0, 0x58, 0xA8 }, // BACK
    { 0x98, 0xC0, 0xB0, 0xFF }, // NEXT
    { 0xFF, 0x0, 0x0, 0x0 },
};

// Ball Picker button results (indices into the rects above). 0-3 are
// ball slots on the current page; 0xFE = PREV page, 0xFD = NEXT page,
// 0xFF = BACK to the action menu.
#define VISIBLE_WILD_MENU_BALL_PICKER_PREV 0xFE
#define VISIBLE_WILD_MENU_BALL_PICKER_NEXT 0xFD
#define VISIBLE_WILD_MENU_BALL_PICKER_BACK 0xFF
static const int sVisibleWildMenuBallPickerResults[] = {
    0, // Ball cell 0
    1, // Ball cell 1
    2, // Ball cell 2
    3, // Ball cell 3
    VISIBLE_WILD_MENU_BALL_PICKER_PREV,
    VISIBLE_WILD_MENU_BALL_PICKER_BACK,
    VISIBLE_WILD_MENU_BALL_PICKER_NEXT,
};

// Ball Picker D-pad layouts (2 wide x 3 tall). The ball grid is two
// columns; the bottom row holds the page buttons. When there is only
// one page there are no PREV/NEXT buttons, so BACK spans the whole
// bottom row. B also cancels the picker (returns to the action menu).
static const u8 sVisibleWildMenuBallPickerLayoutMultiPage[3][2] = {
    { 0x0, 0x1 },
    { 0x2, 0x3 },
    { 0x4, 0x6 },
};
static const u8 sVisibleWildMenuBallPickerLayoutSinglePage[3][2] = {
    { 0x0, 0x1 },
    { 0x2, 0x3 },
    { 0x5, 0x5 },
};

// ---------------------------------------------------------------------------
// Menu state
// ---------------------------------------------------------------------------

typedef enum {
    VISIBLE_WILD_MENU_STATE_ACTION = 0,
    VISIBLE_WILD_MENU_STATE_MOVE,
    VISIBLE_WILD_MENU_STATE_BALL_PICKER, // Phase D: Ball Picker (BAG)
} VisibleWildMenuState;

typedef struct VisibleWildMenuButton {
    Window window;
    const VisibleWildMenuButtonDef *def;
} VisibleWildMenuButton;

struct VisibleWildMenu {
    BattleSystem *battleSys;
    BattleContext *battleCtx;
    BgConfig *bgConfig;

    VisibleWildMenuState state;

    // D-pad cursor, in grid coordinates. Action grid is 3 wide x 2 tall;
    // move grid is 2 wide x 3 tall. The highlighted button is
    // layout[cursorY][cursorX].
    int cursorX;
    int cursorY;

    // B presses on the action menu (two-press RUN): 0 = none, 1 = cursor
    // already moved to RUN once. Reset whenever the cursor moves elsewhere.
    int bPressCount;

    VisibleWildMenuButton buttons[VISIBLE_WILD_MENU_MAX_BUTTONS];
    int numButtons;

    // Tile allocator for the button windows. Reset to 1 whenever a menu
    // state's windows are (re)created; tile 0 stays the blank tile.
    // Character area [0x00000, 0x06000) holds 768 tiles; the action menu
    // uses 650, the move menu 598, so neither overflows.
    u16 nextBaseTile;

    int highlightedButton; // button index the cursor is on, or -1

    int chosenMoveSlot; // 0-3, valid when Update returned FIGHT
    u16 chosenMove; // move ID, valid when Update returned FIGHT

    // Phase D: Ball Picker (BAG). ballItems/ballQuantities are the
    // distinct Ball types in the bag with qty > 0, in
    // sVisibleWildMenuBallItems order; ballCount is how many there are.
    // The picker shows VISIBLE_WILD_MENU_BALLS_PER_PAGE per page.
    u16 ballItems[VISIBLE_WILD_MENU_BALL_PICKER_MAX_BALLS];
    u16 ballQuantities[VISIBLE_WILD_MENU_BALL_PICKER_MAX_BALLS];
    int ballCount;
    int ballPage; // current page, 0-based
    int ballPageCount; // ceil(ballCount / BALLS_PER_PAGE)
    u16 chosenBallItem; // Ball item ID, valid when Update returned ITEM
};

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

// Map one ASCII character to a game charcode. Only the characters the menu
// prints are supported; anything else becomes a space (never a crash).
static charcode_t VisibleWildMenu_AsciiToCharcode(char c)
{
    if (c >= '0' && c <= '9') {
        return (charcode_t)(CHAR_0 + (c - '0'));
    }

    if (c >= 'A' && c <= 'Z') {
        return (charcode_t)(CHAR_A + (c - 'A'));
    }

    if (c >= 'a' && c <= 'z') {
        return (charcode_t)(CHAR_a + (c - 'a'));
    }

    if (c == '/') {
        return CHAR_SLASH;
    }

    if (c == '-') {
        return CHAR_MINUS;
    }

    if (c == '.') {
        return CHAR_PERIOD;
    }

    if (c == ':') {
        return CHAR_COLON;
    }

    return CHAR_SPACE;
}

// Build a heap String from a C (ASCII) string. The caller frees it.
static String *VisibleWildMenu_NewAsciiString(const char *ascii)
{
    size_t len = strlen(ascii);
    String *string = String_Init((u32)len + 1, HEAP_ID_BATTLE);
    charcode_t buf[64];
    size_t i;

    GF_ASSERT(string != NULL);
    GF_ASSERT(len < NELEMS(buf) - 1);

    for (i = 0; i < len; i++) {
        buf[i] = VisibleWildMenu_AsciiToCharcode(ascii[i]);
    }

    buf[len] = CHAR_EOS;
    String_CopyChars(string, buf);

    return string;
}

// Format "cur/max" into buf (e.g. "12/20"). No sprintf: the menu only
// needs decimal ints and this keeps the formatting self-contained.
static void VisibleWildMenu_FormatPP(char *buf, int cur, int max)
{
    char tmp[8];
    int i = 0;
    int j = 0;
    int n;

    // cur
    if (cur == 0) {
        buf[j++] = '0';
    } else {
        n = cur;
        while (n > 0) {
            tmp[i++] = (char)('0' + (n % 10));
            n /= 10;
        }
        while (i > 0) {
            buf[j++] = tmp[--i];
        }
    }

    buf[j++] = '/';

    // max
    i = 0;
    if (max == 0) {
        buf[j++] = '0';
    } else {
        n = max;
        while (n > 0) {
            tmp[i++] = (char)('0' + (n % 10));
            n /= 10;
        }
        while (i > 0) {
            buf[j++] = tmp[--i];
        }
    }

    buf[j] = '\0';
}

// TRUE when the player's lead has no usable move (every non-empty move slot
// is at 0 PP). The FIGHT button then goes straight to Struggle instead of
// showing an empty move grid. A lead with no moves at all is the same case
// (a moveless Pokemon struggles), so reaching the end of the loop is TRUE
// either way.
static BOOL VisibleWildMenu_AllMovesNoPP(VisibleWildMenu *menu)
{
    BattleMon *mon = &menu->battleCtx->battleMons[BATTLER_PLAYER_1];
    int i;

    for (i = 0; i < LEARNED_MOVES_MAX; i++) {
        if (mon->moves[i] != MOVE_NONE && mon->ppCur[i] > 0) {
            return FALSE;
        }
    }

    return TRUE;
}

// The deny sound for BAG / POKEMON (not in Step 4) and for picking a
// 0-PP or empty move slot. There is no SE_ERROR constant in this codebase
// (grep: zero hits in src/ or include/), so the short "thud" the game
// uses for a bumped-into-wall / cannot-do-that is used instead:
// SEQ_SE_DP_WALL_HIT exists in res/sound/pl_sound_data.json, so
// SEQ_SE_DP_WALL_HIT_sseq is generated at build time.
static void VisibleWildMenu_PlayDenySound(void)
{
    Sound_PlayEffect(SEQ_SE_DP_WALL_HIT_sseq);
}

// ---------------------------------------------------------------------------
// Window drawing
// ---------------------------------------------------------------------------

// Draw one button: fill the box, draw a 1 px border, and print its label.
// highlighted buttons get the gold fill; the rest get the slate fill.
// Labels are rendered synchronously (TEXT_SPEED_NO_TRANSFER) into the
// window pixels, exactly like VisibleWildHud_DrawBattlerName does.
static void VisibleWildMenu_DrawButton(VisibleWildMenu *menu, VisibleWildMenuButton *button, BOOL highlighted)
{
    Window *window = &button->window;
    const VisibleWildMenuButtonDef *def = button->def;
    u16 pxWidth = (u16)(def->tileWidth * 8);
    u16 pxHeight = (u16)(def->tileHeight * 8);
    u8 fillColor = highlighted ? VISIBLE_WILD_MENU_PALETTE_CURSOR : VISIBLE_WILD_MENU_PALETTE_FILL;
    TextColor labelColor = TEXT_COLOR(VISIBLE_WILD_MENU_PALETTE_TEXT, VISIBLE_WILD_MENU_PALETTE_SHADOW, fillColor);
    String *label;
    char ppBuf[16];

    // Box fill.
    Window_FillRectWithColor(window, fillColor, 0, 0, pxWidth, pxHeight);

    // 1 px border, top and left in the border colour, bottom and right in
    // the shadow colour (a cheap raised-edge look).
    Window_FillRectWithColor(window, VISIBLE_WILD_MENU_PALETTE_BORDER, 0, 0, pxWidth, 1);
    Window_FillRectWithColor(window, VISIBLE_WILD_MENU_PALETTE_BORDER, 0, 0, 1, pxHeight);
    Window_FillRectWithColor(window, VISIBLE_WILD_MENU_PALETTE_SHADOW, 0, pxHeight - 1, pxWidth, 1);
    Window_FillRectWithColor(window, VISIBLE_WILD_MENU_PALETTE_SHADOW, pxWidth - 1, 0, 1, pxHeight);

    if (menu->state == VISIBLE_WILD_MENU_STATE_ACTION) {
        static const char *sActionLabels[VISIBLE_WILD_MENU_ACTION_BUTTON_COUNT] = {
            "FIGHT",
            "BAG",
            "POKEMON",
            "RUN",
        };

        label = VisibleWildMenu_NewAsciiString(sActionLabels[button->def->buttonIndex]);
        Text_AddPrinterWithParamsAndColor(window, FONT_SYSTEM, label, 8, (pxHeight - 16) / 2, TEXT_SPEED_NO_TRANSFER, labelColor, NULL);
        String_Free(label);
    } else if (menu->state == VISIBLE_WILD_MENU_STATE_BALL_PICKER) {
        // Phase D: Ball Picker. Ball cells show "<Ball Name> x<Qty>"
        // (the name from the game's item table); the bottom bar is
        // PREV / BACK / NEXT. A ball cell past the page's ball count is
        // never created, so every cell here has a ball.
        if (button->def->buttonIndex <= 3) {
            int ballSlot = menu->ballPage * VISIBLE_WILD_MENU_BALLS_PER_PAGE + button->def->buttonIndex;
            u16 ballItem = menu->ballItems[ballSlot];
            u16 qty = menu->ballQuantities[ballSlot];
            char qtyBuf[8];
            int qi = 0;
            int qn = qty;
            int qj;

            label = String_Init(32, HEAP_ID_BATTLE);
            Item_LoadName(label, ballItem, HEAP_ID_BATTLE);
            String_AppendChar(label, CHAR_SPACE);
            String_AppendChar(label, CHAR_x);

            // Append the quantity as decimal digits.
            if (qn == 0) {
                qtyBuf[qi++] = '0';
            } else {
                char tmp[8];
                int ti = 0;

                while (qn > 0) {
                    tmp[ti++] = (char)('0' + (qn % 10));
                    qn /= 10;
                }
                while (ti > 0) {
                    qtyBuf[qi++] = tmp[--ti];
                }
            }
            qtyBuf[qi] = '\0';

            for (qj = 0; qj < qi; qj++) {
                String_AppendChar(label, VisibleWildMenu_AsciiToCharcode(qtyBuf[qj]));
            }

            Text_AddPrinterWithParamsAndColor(window, FONT_SYSTEM, label, 8, (pxHeight - 16) / 2, TEXT_SPEED_NO_TRANSFER, labelColor, NULL);
            String_Free(label);
        } else {
            static const char *sBallPickerBarLabels[] = {
                "PREV",
                "BACK",
                "NEXT",
            };

            // buttonIndex 4 = PREV, 5 = BACK, 6 = NEXT.
            label = VisibleWildMenu_NewAsciiString(sBallPickerBarLabels[button->def->buttonIndex - 4]);
            Text_AddPrinterWithParamsAndColor(window, FONT_SYSTEM, label, 8, (pxHeight - 16) / 2, TEXT_SPEED_NO_TRANSFER, labelColor, NULL);
            String_Free(label);
        }
    } else {
        int slot;

        if (button->def->buttonIndex == 0) {
            // BACK
            label = VisibleWildMenu_NewAsciiString("BACK");
            Text_AddPrinterWithParamsAndColor(window, FONT_SYSTEM, label, 8, (pxHeight - 16) / 2, TEXT_SPEED_NO_TRANSFER, labelColor, NULL);
            String_Free(label);
        } else {
            BattleMon *mon = &menu->battleCtx->battleMons[BATTLER_PLAYER_1];
            u16 move;
            int curPP;
            int maxPP;
            TextColor ppColor;

            slot = button->def->buttonIndex - 1;
            move = mon->moves[slot];

            if (move == MOVE_NONE) {
                // Empty slot: nothing to print (the button is inert).
                Window_ScheduleCopyToVRAM(window);
                return;
            }

            label = MessageUtil_MoveName(move, HEAP_ID_BATTLE);
            Text_AddPrinterWithParamsAndColor(window, FONT_SYSTEM, label, 8, 4, TEXT_SPEED_NO_TRANSFER, labelColor, NULL);
            String_Free(label);

            curPP = mon->ppCur[slot];
            maxPP = MoveTable_CalcMaxPP(move, mon->ppUps[slot]);
            VisibleWildMenu_FormatPP(ppBuf, curPP, maxPP);

            ppColor = TEXT_COLOR(curPP == 0 ? VISIBLE_WILD_MENU_PALETTE_ZERO_PP : VISIBLE_WILD_MENU_PALETTE_SECONDARY,
                VISIBLE_WILD_MENU_PALETTE_SHADOW,
                fillColor);
            label = VisibleWildMenu_NewAsciiString(ppBuf);
            Text_AddPrinterWithParamsAndColor(window, FONT_SYSTEM, label, 8, 24, TEXT_SPEED_NO_TRANSFER, ppColor, NULL);
            String_Free(label);
        }
    }

    Window_ScheduleCopyToVRAM(window);
}

// Create the button windows for the current state and draw them all.
// Every window gets a fresh baseTile from the menu's allocator.
static void VisibleWildMenu_CreateButtons(VisibleWildMenu *menu)
{
    const VisibleWildMenuButtonDef *defs;
    int count;
    int i;

    if (menu->state == VISIBLE_WILD_MENU_STATE_ACTION) {
        defs = sVisibleWildMenuActionButtons;
        count = VISIBLE_WILD_MENU_ACTION_BUTTON_COUNT;
    } else if (menu->state == VISIBLE_WILD_MENU_STATE_BALL_PICKER) {
        // Phase D: the picker creates one button per ball cell on this
        // page, plus BACK, plus PREV/NEXT when there is more than one
        // page. The defs are assigned by buttonIndex (not creation
        // order), so build the button-index list first.
        int buttonIndices[VISIBLE_WILD_MENU_MAX_BUTTONS];
        int ballsOnPage = menu->ballCount - menu->ballPage * VISIBLE_WILD_MENU_BALLS_PER_PAGE;

        if (ballsOnPage > VISIBLE_WILD_MENU_BALLS_PER_PAGE) {
            ballsOnPage = VISIBLE_WILD_MENU_BALLS_PER_PAGE;
        }

        count = 0;
        for (i = 0; i < ballsOnPage; i++) {
            buttonIndices[count++] = i; // ball cells 0-3
        }

        if (menu->ballPageCount > 1) {
            buttonIndices[count++] = 4; // PREV
        }

        buttonIndices[count++] = 5; // BACK

        if (menu->ballPageCount > 1) {
            buttonIndices[count++] = 6; // NEXT
        }

        menu->numButtons = count;
        menu->nextBaseTile = 1;

        for (i = 0; i < count; i++) {
            VisibleWildMenuButton *button = &menu->buttons[i];
            const VisibleWildMenuButtonDef *def = &sVisibleWildMenuBallPickerButtons[buttonIndices[i]];
            u16 tiles = (u16)(def->tileWidth * def->tileHeight);

            button->def = def;
            Window_Add(menu->bgConfig,
                &button->window,
                BG_LAYER_SUB_0,
                def->tileLeft,
                def->tileTop,
                def->tileWidth,
                def->tileHeight,
                0, // palette slot 0 (the menu palette)
                menu->nextBaseTile);
            menu->nextBaseTile += tiles;

            // Window_Add allocates pixels but does not write the tilemap;
            // PutToTilemap writes the tile indices, and the tilemap transfer
            // below pushes them to VRAM.
            Window_PutToTilemap(&button->window);
        }

        // Push the tilemap for the new windows to VRAM. The buttons are drawn
        // by VisibleWildMenu_RedrawHighlight (called right after this), which
        // fills the pixels, prints the labels, and schedules the pixel copy.
        Bg_ScheduleTilemapTransfer(menu->bgConfig, BG_LAYER_SUB_0);
        return;
    } else {
        defs = sVisibleWildMenuMoveButtons;
        count = VISIBLE_WILD_MENU_MOVE_BUTTON_COUNT;
    }

    menu->numButtons = count;
    menu->nextBaseTile = 1;

    for (i = 0; i < count; i++) {
        VisibleWildMenuButton *button = &menu->buttons[i];
        u16 tiles = (u16)(defs[i].tileWidth * defs[i].tileHeight);

        button->def = &defs[i];
        Window_Add(menu->bgConfig,
            &button->window,
            BG_LAYER_SUB_0,
            defs[i].tileLeft,
            defs[i].tileTop,
            defs[i].tileWidth,
            defs[i].tileHeight,
            0, // palette slot 0 (the menu palette)
            menu->nextBaseTile);
        menu->nextBaseTile += tiles;

        // Window_Add allocates pixels but does not write the tilemap;
        // PutToTilemap writes the tile indices, and the tilemap transfer
        // below pushes them to VRAM.
        Window_PutToTilemap(&button->window);
    }

    // Push the tilemap for the new windows to VRAM. The buttons are drawn
    // by VisibleWildMenu_RedrawHighlight (called right after this), which
    // fills the pixels, prints the labels, and schedules the pixel copy.
    Bg_ScheduleTilemapTransfer(menu->bgConfig, BG_LAYER_SUB_0);
}

// Remove every button window (frees the pixel buffers) and clear the
// SUB_0 tilemap, so the next menu state starts from a clean screen.
static void VisibleWildMenu_RemoveButtons(VisibleWildMenu *menu)
{
    int i;

    for (i = 0; i < menu->numButtons; i++) {
        Window_Remove(&menu->buttons[i].window);
    }

    menu->numButtons = 0;
    Bg_ClearTilemap(menu->bgConfig, BG_LAYER_SUB_0);
    Bg_ScheduleTilemapTransfer(menu->bgConfig, BG_LAYER_SUB_0);
}

// Re-draw all buttons, highlighting the one the cursor is on. Only called
// when the highlighted button actually changes (or on state change), so
// the pixels are not re-rendered every frame.
static void VisibleWildMenu_RedrawHighlight(VisibleWildMenu *menu)
{
    int i;
    int highlighted = -1;

    if (menu->state == VISIBLE_WILD_MENU_STATE_ACTION) {
        highlighted = sVisibleWildMenuActionLayout[menu->cursorY][menu->cursorX];
    } else if (menu->state == VISIBLE_WILD_MENU_STATE_BALL_PICKER) {
        // Phase D: the picker layout depends on the page count (PREV/NEXT
        // only exist when there is more than one page).
        if (menu->ballPageCount > 1) {
            highlighted = sVisibleWildMenuBallPickerLayoutMultiPage[menu->cursorY][menu->cursorX];
        } else {
            highlighted = sVisibleWildMenuBallPickerLayoutSinglePage[menu->cursorY][menu->cursorX];
        }
    } else {
        highlighted = sVisibleWildMenuMoveLayout[menu->cursorY][menu->cursorX];
    }

    if (highlighted == menu->highlightedButton) {
        return;
    }

    menu->highlightedButton = highlighted;

    for (i = 0; i < menu->numButtons; i++) {
        VisibleWildMenuButton *button = &menu->buttons[i];
        BOOL isHighlighted = (button->def->buttonIndex == highlighted);

        VisibleWildMenu_DrawButton(menu, button, isHighlighted);
    }
}

// Switch to the move menu (FIGHT was pressed and at least one move has PP).
static void VisibleWildMenu_SwitchToMoveMenu(VisibleWildMenu *menu)
{
    VisibleWildMenu_RemoveButtons(menu);
    menu->state = VISIBLE_WILD_MENU_STATE_MOVE;
    menu->cursorX = 0;
    menu->cursorY = 0;
    menu->bPressCount = 0;
    menu->highlightedButton = -1;
    VisibleWildMenu_CreateButtons(menu);
    VisibleWildMenu_RedrawHighlight(menu);
}

// Switch back to the action menu (B on the move menu).
static void VisibleWildMenu_SwitchToActionMenu(VisibleWildMenu *menu)
{
    VisibleWildMenu_RemoveButtons(menu);
    menu->state = VISIBLE_WILD_MENU_STATE_ACTION;
    menu->cursorX = 0;
    menu->cursorY = 0;
    menu->bPressCount = 0;
    menu->highlightedButton = -1;
    VisibleWildMenu_CreateButtons(menu);
    VisibleWildMenu_RedrawHighlight(menu);
}

// Phase D: scan the bag for the Ball items with a quantity > 0 and
// rebuild the picker's ball list (in sVisibleWildMenuBallItems order).
// Returns the number of distinct Ball types found. The picker shows
// VISIBLE_WILD_MENU_BALLS_PER_PAGE per page.
static int VisibleWildMenu_ScanBagForBalls(VisibleWildMenu *menu)
{
    Bag *bag = BattleSystem_GetBag(menu->battleSys);
    int i;

    menu->ballCount = 0;

    for (i = 0; i < VISIBLE_WILD_MENU_BALL_ITEM_COUNT; i++) {
        u16 qty = Bag_GetItemQuantity(bag, sVisibleWildMenuBallItems[i], HEAP_ID_BATTLE);

        if (qty > 0) {
            menu->ballItems[menu->ballCount] = sVisibleWildMenuBallItems[i];
            menu->ballQuantities[menu->ballCount] = qty;
            menu->ballCount++;
        }
    }

    menu->ballPageCount = (menu->ballCount + VISIBLE_WILD_MENU_BALLS_PER_PAGE - 1) / VISIBLE_WILD_MENU_BALLS_PER_PAGE;
    return menu->ballCount;
}

// Phase D: switch to the Ball Picker (BAG was pressed and the bag has
// at least one Ball). The ball list is rescanned each time the picker
// opens, so a Ball consumed by a previous throw is already gone.
static void VisibleWildMenu_SwitchToBallPicker(VisibleWildMenu *menu)
{
    VisibleWildMenu_RemoveButtons(menu);
    menu->state = VISIBLE_WILD_MENU_STATE_BALL_PICKER;
    menu->cursorX = 0;
    menu->cursorY = 0;
    menu->bPressCount = 0;
    menu->ballPage = 0;
    menu->highlightedButton = -1;
    VisibleWildMenu_CreateButtons(menu);
    VisibleWildMenu_RedrawHighlight(menu);
}

// Phase D: rebuild the picker buttons for the current page (after a
// PREV/NEXT page change). The state and cursor stay in the picker.
static void VisibleWildMenu_RefreshBallPickerPage(VisibleWildMenu *menu)
{
    VisibleWildMenu_RemoveButtons(menu);
    menu->cursorX = 0;
    menu->cursorY = 0;
    menu->highlightedButton = -1;
    VisibleWildMenu_CreateButtons(menu);
    VisibleWildMenu_RedrawHighlight(menu);
}

// ---------------------------------------------------------------------------
// D-pad cursor movement (mirrors BattleSystem_MoveCursor,
// battle_subscreen.c:3695). The layouts have no 0xff holes, so the
// hole-skip loops never fire, but they are kept so the behaviour matches
// vanilla exactly if a layout ever gains one. Returns the key pressed
// (PAD_KEY_*, PAD_BUTTON_A, PAD_BUTTON_B) or 0 when nothing was pressed.
// When the cursor lands on the same button it started on, it is reverted
// (so FIGHT, which spans all three columns of row 0, does not move).
// ---------------------------------------------------------------------------

typedef struct VisibleWildMenuCursor {
    int x;
    int y;
} VisibleWildMenuCursor;

static u32 VisibleWildMenu_MoveCursor(VisibleWildMenuCursor *cursor, int width, int height, const u8 *layout)
{
    int y = cursor->y;
    int x = cursor->x;
    u32 key;

    if (cursor->x >= width) {
        cursor->x = width - 1;
    }

    if (cursor->y >= height) {
        cursor->y = height - 1;
    }

    x = cursor->x;
    y = cursor->y;

    if (gSystem.pressedKeys & PAD_KEY_UP) {
        cursor->y--;

        if (cursor->y < 0) {
            cursor->y = 0;
        }

        if (layout != NULL) {
            while (layout[width * cursor->y + cursor->x] == 0xff) {
                cursor->y--;

                if (cursor->y < 0) {
                    cursor->y = y;
                    break;
                }
            }
        }

        key = PAD_KEY_UP;
    } else if (gSystem.pressedKeys & PAD_KEY_DOWN) {
        cursor->y++;

        if (cursor->y >= height) {
            cursor->y = height - 1;
        }

        if (layout != NULL) {
            while (layout[width * cursor->y + cursor->x] == 0xff) {
                cursor->y++;

                if (cursor->y >= height) {
                    cursor->y = y;
                    break;
                }
            }
        }

        key = PAD_KEY_DOWN;
    } else if (gSystem.pressedKeys & PAD_KEY_LEFT) {
        cursor->x--;

        if (cursor->x < 0) {
            cursor->x = 0;
        }

        if (layout != NULL) {
            while (layout[width * cursor->y + cursor->x] == 0xff) {
                cursor->x--;

                if (cursor->x < 0) {
                    cursor->x = x;
                    break;
                }
            }
        }

        key = PAD_KEY_LEFT;
    } else if (gSystem.pressedKeys & PAD_KEY_RIGHT) {
        cursor->x++;

        if (cursor->x >= width) {
            cursor->x = width - 1;
        }

        if (layout != NULL) {
            while (layout[width * cursor->y + cursor->x] == 0xff) {
                cursor->x++;

                if (cursor->x >= width) {
                    cursor->x = x;
                    break;
                }
            }
        }

        key = PAD_KEY_RIGHT;
    } else if (gSystem.pressedKeys & PAD_BUTTON_A) {
        key = PAD_BUTTON_A;
    } else if (gSystem.pressedKeys & PAD_BUTTON_B) {
        key = PAD_BUTTON_B;
    } else {
        return 0;
    }

    if (layout != NULL) {
        int prevButtonIndex = layout[width * y + x];
        int newButtonIndex = layout[width * cursor->y + cursor->x];

        if (prevButtonIndex == newButtonIndex) {
            cursor->x = x;
            cursor->y = y;
        }
    }

    return key;
}

// ---------------------------------------------------------------------------
// Choice handling
// ---------------------------------------------------------------------------

// Handle one action-menu choice (from touch or D-pad A). buttonIndex is
// the index into sVisibleWildMenuActionRects / Results.
static VisibleWildMenuResult VisibleWildMenu_HandleActionChoice(VisibleWildMenu *menu, int buttonIndex)
{
    int result = sVisibleWildMenuActionResults[buttonIndex];

    switch (result) {
    case PLAYER_INPUT_FIGHT:
        // FIGHT: if every move is at 0 PP, bypass the move grid and go
        // straight to Struggle. Otherwise show the move menu.
        if (VisibleWildMenu_AllMovesNoPP(menu)) {
            return VISIBLE_WILD_MENU_STRUGGLE;
        }

        VisibleWildMenu_SwitchToMoveMenu(menu);
        return VISIBLE_WILD_MENU_WAITING;

    case PLAYER_INPUT_ITEM: // BAG: Phase D Ball Picker
        // No Balls in the bag: deny and stay on the Action Menu.
        if (VisibleWildMenu_ScanBagForBalls(menu) == 0) {
            VisibleWildMenu_PlayDenySound();
            return VISIBLE_WILD_MENU_WAITING;
        }

        VisibleWildMenu_SwitchToBallPicker(menu);
        return VISIBLE_WILD_MENU_WAITING;

    case PLAYER_INPUT_PARTY: // POKEMON, not in Step 4
        VisibleWildMenu_PlayDenySound();
        return VISIBLE_WILD_MENU_WAITING;

    case PLAYER_INPUT_RUN:
        return VISIBLE_WILD_MENU_RUN;

    default:
        GF_ASSERT(FALSE);
        return VISIBLE_WILD_MENU_WAITING;
    }
}

// Handle one move-menu choice (from touch or D-pad A). buttonIndex is the
// index into sVisibleWildMenuMoveRects / Results (0 = BACK, 1-4 = slot).
static VisibleWildMenuResult VisibleWildMenu_HandleMoveChoice(VisibleWildMenu *menu, int buttonIndex)
{
    int result = sVisibleWildMenuMoveResults[buttonIndex];
    BattleMon *mon;
    int slot;

    if (result == 0xFF) {
        // BACK: return to the action menu.
        VisibleWildMenu_SwitchToActionMenu(menu);
        return VISIBLE_WILD_MENU_WAITING;
    }

    slot = result - 1;
    mon = &menu->battleCtx->battleMons[BATTLER_PLAYER_1];

    if (mon->moves[slot] == MOVE_NONE || mon->ppCur[slot] == 0) {
        // Empty slot or 0 PP: not selectable.
        VisibleWildMenu_PlayDenySound();
        return VISIBLE_WILD_MENU_WAITING;
    }

    menu->chosenMoveSlot = slot;
    menu->chosenMove = mon->moves[slot];
    return VISIBLE_WILD_MENU_FIGHT;
}

// Phase D: handle one Ball Picker choice (from touch or D-pad A).
// buttonIndex is the index into sVisibleWildMenuBallPickerRects /
// Results (0-3 = ball slot on the current page, PREV / BACK / NEXT).
static VisibleWildMenuResult VisibleWildMenu_HandleBallPickerChoice(VisibleWildMenu *menu, int buttonIndex)
{
    int result = sVisibleWildMenuBallPickerResults[buttonIndex];
    int ballSlot;

    if (result == VISIBLE_WILD_MENU_BALL_PICKER_BACK) {
        // BACK: return to the Action Menu without consuming a turn.
        VisibleWildMenu_SwitchToActionMenu(menu);
        return VISIBLE_WILD_MENU_WAITING;
    }

    if (result == VISIBLE_WILD_MENU_BALL_PICKER_PREV) {
        if (menu->ballPage > 0) {
            menu->ballPage--;
            VisibleWildMenu_RefreshBallPickerPage(menu);
        }

        return VISIBLE_WILD_MENU_WAITING;
    }

    if (result == VISIBLE_WILD_MENU_BALL_PICKER_NEXT) {
        if (menu->ballPage < menu->ballPageCount - 1) {
            menu->ballPage++;
            VisibleWildMenu_RefreshBallPickerPage(menu);
        }

        return VISIBLE_WILD_MENU_WAITING;
    }

    // A ball cell: the slot on the current page. A cell past the page's
    // ball count is never created, so the slot is always in range.
    ballSlot = menu->ballPage * VISIBLE_WILD_MENU_BALLS_PER_PAGE + result;

    if (ballSlot >= menu->ballCount) {
        VisibleWildMenu_PlayDenySound();
        return VISIBLE_WILD_MENU_WAITING;
    }

    menu->chosenBallItem = menu->ballItems[ballSlot];
    return VISIBLE_WILD_MENU_ITEM;
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

VisibleWildMenu *VisibleWildMenu_New(BattleSystem *battleSys, BgConfig *bgConfig)
{
    VisibleWildMenu *menu = Heap_Alloc(HEAP_ID_BATTLE, sizeof(VisibleWildMenu));

    GF_ASSERT(menu != NULL);
    GF_ASSERT(battleSys != NULL);
    GF_ASSERT(bgConfig != NULL);

    MI_CpuClear8(menu, sizeof(VisibleWildMenu));

    menu->battleSys = battleSys;
    menu->battleCtx = battleSys->battleCtx;
    menu->bgConfig = bgConfig;
    menu->state = VISIBLE_WILD_MENU_STATE_ACTION;
    menu->cursorX = 0;
    menu->cursorY = 0;
    menu->bPressCount = 0;
    menu->highlightedButton = -1;
    menu->chosenMoveSlot = 0;
    menu->chosenMove = MOVE_NONE;

    // Phase D: Ball Picker starts empty; the list is scanned when BAG
    // is pressed.
    menu->ballCount = 0;
    menu->ballPage = 0;
    menu->ballPageCount = 0;
    menu->chosenBallItem = ITEM_NONE;

    // REQUIRED: re-initialize SUB_0 before the first Window_Add.
    // PoketchUnavailableScreen_Exit freed the tilemap buffer, and
    // Window_Add silently returns when it is NULL.
    Bg_InitFromTemplate(bgConfig, BG_LAYER_SUB_0, &sVisibleWildMenuSub0Template, BG_TYPE_STATIC);

    // 16-color UI palette into sub-BG palette slot 0.
    GXS_LoadBGPltt(sVisibleWildMenuPalette, 0, 0x20);

    // Build and draw the action menu.
    VisibleWildMenu_CreateButtons(menu);
    VisibleWildMenu_RedrawHighlight(menu);

    return menu;
}

VisibleWildMenuResult VisibleWildMenu_Update(VisibleWildMenu *menu)
{
    VisibleWildMenuCursor cursor;
    u32 key;
    int buttonIndex;

    GF_ASSERT(menu != NULL);

    if (menu->state == VISIBLE_WILD_MENU_STATE_BALL_PICKER) {
        // Phase D: Ball Picker. Touch first, D-pad fallback. B or BACK
        // returns to the Action Menu without consuming a turn.
        buttonIndex = TouchScreen_CheckRectanglePressed(sVisibleWildMenuBallPickerRects);

        if (buttonIndex != TOUCHSCREEN_INPUT_NONE) {
            return VisibleWildMenu_HandleBallPickerChoice(menu, buttonIndex);
        }

        cursor.x = menu->cursorX;
        cursor.y = menu->cursorY;

        if (menu->ballPageCount > 1) {
            key = VisibleWildMenu_MoveCursor(&cursor, 2, 3, (const u8 *)sVisibleWildMenuBallPickerLayoutMultiPage);
        } else {
            key = VisibleWildMenu_MoveCursor(&cursor, 2, 3, (const u8 *)sVisibleWildMenuBallPickerLayoutSinglePage);
        }

        if (key == 0) {
            return VISIBLE_WILD_MENU_WAITING;
        }

        if (key == PAD_BUTTON_A) {
            if (menu->ballPageCount > 1) {
                buttonIndex = sVisibleWildMenuBallPickerLayoutMultiPage[cursor.y][cursor.x];
            } else {
                buttonIndex = sVisibleWildMenuBallPickerLayoutSinglePage[cursor.y][cursor.x];
            }

            return VisibleWildMenu_HandleBallPickerChoice(menu, buttonIndex);
        }

        if (key == PAD_BUTTON_B) {
            // B on the picker returns to the Action Menu.
            VisibleWildMenu_SwitchToActionMenu(menu);
            return VISIBLE_WILD_MENU_WAITING;
        }

        menu->cursorX = cursor.x;
        menu->cursorY = cursor.y;
        VisibleWildMenu_RedrawHighlight(menu);
        return VISIBLE_WILD_MENU_WAITING;
    }

    if (menu->state == VISIBLE_WILD_MENU_STATE_ACTION) {
        // Touch first (BattleSystem_MenuInput order).
        buttonIndex = TouchScreen_CheckRectanglePressed(sVisibleWildMenuActionRects);

        if (buttonIndex != TOUCHSCREEN_INPUT_NONE) {
            menu->bPressCount = 0;
            return VisibleWildMenu_HandleActionChoice(menu, buttonIndex);
        }

        // D-pad fallback.
        cursor.x = menu->cursorX;
        cursor.y = menu->cursorY;
        key = VisibleWildMenu_MoveCursor(&cursor, 3, 2, (const u8 *)sVisibleWildMenuActionLayout);

        if (key == 0) {
            return VISIBLE_WILD_MENU_WAITING;
        }

        if (key == PAD_BUTTON_A) {
            buttonIndex = sVisibleWildMenuActionLayout[cursor.y][cursor.x];
            menu->bPressCount = 0;
            return VisibleWildMenu_HandleActionChoice(menu, buttonIndex);
        }

        if (key == PAD_BUTTON_B) {
            // Two-press RUN: first press moves the cursor to RUN, second
            // press runs. (Vanilla: B on the action menu cancels to RUN.)
            if (menu->bPressCount == 0) {
                menu->cursorX = 1; // RUN is at (1, 1) in the action grid
                menu->cursorY = 1;
                menu->bPressCount = 1;
                VisibleWildMenu_RedrawHighlight(menu);
                return VISIBLE_WILD_MENU_WAITING;
            }

            return VISIBLE_WILD_MENU_RUN;
        }

        // A D-pad move: update the cursor and the highlight. Moving off
        // RUN resets the two-press B count.
        menu->cursorX = cursor.x;
        menu->cursorY = cursor.y;
        menu->bPressCount = 0;
        VisibleWildMenu_RedrawHighlight(menu);
        return VISIBLE_WILD_MENU_WAITING;
    } else {
        // Move menu.
        buttonIndex = TouchScreen_CheckRectanglePressed(sVisibleWildMenuMoveRects);

        if (buttonIndex != TOUCHSCREEN_INPUT_NONE) {
            return VisibleWildMenu_HandleMoveChoice(menu, buttonIndex);
        }

        cursor.x = menu->cursorX;
        cursor.y = menu->cursorY;
        key = VisibleWildMenu_MoveCursor(&cursor, 2, 3, (const u8 *)sVisibleWildMenuMoveLayout);

        if (key == 0) {
            return VISIBLE_WILD_MENU_WAITING;
        }

        if (key == PAD_BUTTON_A) {
            buttonIndex = sVisibleWildMenuMoveLayout[cursor.y][cursor.x];
            return VisibleWildMenu_HandleMoveChoice(menu, buttonIndex);
        }

        if (key == PAD_BUTTON_B) {
            // B on the move menu returns to the action menu.
            VisibleWildMenu_SwitchToActionMenu(menu);
            return VISIBLE_WILD_MENU_WAITING;
        }

        menu->cursorX = cursor.x;
        menu->cursorY = cursor.y;
        VisibleWildMenu_RedrawHighlight(menu);
        return VISIBLE_WILD_MENU_WAITING;
    }
}

int VisibleWildMenu_GetChosenMoveSlot(VisibleWildMenu *menu)
{
    GF_ASSERT(menu != NULL);
    return menu->chosenMoveSlot;
}

u16 VisibleWildMenu_GetChosenMove(VisibleWildMenu *menu)
{
    GF_ASSERT(menu != NULL);
    return menu->chosenMove;
}

u16 VisibleWildMenu_GetChosenBallItem(VisibleWildMenu *menu)
{
    GF_ASSERT(menu != NULL);
    return menu->chosenBallItem;
}

void VisibleWildMenu_Delete(VisibleWildMenu *menu)
{
    GF_ASSERT(menu != NULL);

    // 1. Remove every button window (frees the pixel buffers).
    VisibleWildMenu_RemoveButtons(menu);

    // 2. Clear the SUB_0 tilemap (the windows' tile indices are gone).
    Bg_ClearTilemap(menu->bgConfig, BG_LAYER_SUB_0);
    Bg_ScheduleTilemapTransfer(menu->bgConfig, BG_LAYER_SUB_0);

    // 3. Free the SUB_0 tilemap buffer. State 3's
    // FieldSystem_InitBottomScreen re-initializes SUB_0 from scratch.
    Bg_FreeTilemapBuffer(menu->bgConfig, BG_LAYER_SUB_0);

    Heap_Free(menu);
}
