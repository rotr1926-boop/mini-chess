/*
 * mini-chess-gui - pure game/UI logic shared by the SDL front end and tests.
 *
 * This module deliberately has no SDL dependency: it maps board squares to
 * window pixels, implements the click/selection/promotion state machine on
 * top of the engine's rules core, formats SAN and status text, and parses
 * the UCI lines the GUI cares about.  The engine's rule core (board, movegen,
 * attacks, zobrist) is linked in; no chess rules are duplicated here.
 */
#ifndef MINI_CHESS_GUI_LOGIC_H
#define MINI_CHESS_GUI_LOGIC_H

#include "board.h"
#include "movegen.h"

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/* Logical window geometry. */
#define GUI_WINDOW_W 1120
#define GUI_WINDOW_H 760
#define GUI_BOARD_X 28
#define GUI_BOARD_Y 40
#define GUI_SQ 85
#define GUI_BOARD_PX (GUI_SQ * 8)

typedef struct {
    int x, y, w, h;
} GuiRect;

typedef enum {
    GUI_BTN_NONE = -1,
    GUI_BTN_NEW = 0,
    GUI_BTN_UNDO,
    GUI_BTN_FLIP,
    GUI_BTN_WHITE,
    GUI_BTN_BLACK,
    GUI_BTN_TIME_DEC,
    GUI_BTN_TIME_INC,
    GUI_BTN_COUNT
} GuiButton;

typedef struct {
    GuiRect board;
    GuiRect status_card;
    GuiRect engine_strip;
    GuiRect new_game;
    GuiRect undo;
    GuiRect flip;
    GuiRect play_white;
    GuiRect play_black;
    GuiRect time_dec;
    GuiRect time_value;
    GuiRect time_inc;
    GuiRect history;
} GuiLayout;

/* Initializes the shared rules core (attack tables + Zobrist tables).  Must be
 * called once before any other gui_logic function. */
void gui_logic_init(void);

void gui_layout_init(GuiLayout *l);
bool gui_rect_contains(const GuiRect *r, int px, int py);
int gui_hit_button(const GuiLayout *l, int px, int py);

/* Square <-> pixel mapping for the current board orientation. */
void gui_square_rect(const GuiLayout *l, int sq, bool flipped,
                     int *x, int *y, int *w, int *h);
int gui_pixel_to_square(const GuiLayout *l, bool flipped, int px, int py);

/* Promotion overlay geometry: four choices in display order Q, R, B, N. */
void gui_promo_layout(const GuiLayout *l, GuiRect choices[4], GuiRect *card);
int gui_hit_promo(const GuiLayout *l, int px, int py);
extern const int gui_promo_types[4]; /* QUEEN, ROOK, BISHOP, KNIGHT */

/* ---------------- UCI line parsing ---------------- */

typedef struct {
    bool valid;
    int depth;
    int seldepth;
    bool score_is_mate;
    int score_raw;       /* from the engine side-to-move perspective */
    int score_cp_white;  /* White's perspective */
    int score_mate_white;/* White's perspective; +N White mates, -N Black mates */
    uint64_t nodes;
    uint64_t nps;
    int time_ms;
    char pv[160];
} GuiEngineInfo;

/* Parses an engine "info ..." line.  Returns false for "info string ..." and
 * lines without any numeric search fields.  pos_side is the side that was to
 * move when the engine searched (used to convert the score to White's POV). */
bool gui_parse_info_line(const char *line, int pos_side, GuiEngineInfo *out);
bool gui_parse_bestmove_line(const char *line, char out[8]);

/* ---------------- Game state ---------------- */

typedef enum {
    GUI_RESULT_ONGOING = 0,
    GUI_RESULT_CHECKMATE,
    GUI_RESULT_STALEMATE,
    GUI_RESULT_DRAW_FIFTY,
    GUI_RESULT_DRAW_REPETITION,
    GUI_RESULT_DRAW_MATERIAL
} GuiResult;

typedef enum {
    GUI_CLICK_IGNORED = 0,
    GUI_CLICK_SELECTED,
    GUI_CLICK_DESELECTED,
    GUI_CLICK_SWITCHED,
    GUI_CLICK_MOVED,
    GUI_CLICK_PROMO
} GuiClickResult;

typedef struct {
    Position pos;

    /* Configured initial position (used by New Game and position commands). */
    char cfg_fen[160];
    bool cfg_startpos;
    char start_fen[160];

    int human_color;
    bool flipped;

    /* Selection and legal destinations for the selected piece. */
    int selected; /* NO_SQUARE when nothing is selected */
    Move selected_moves[64];
    int selected_count;

    /* Promotion overlay. */
    bool promo_active;
    int promo_from;
    int promo_to;
    Move promo_moves[4]; /* indexed by display order Q, R, B, N */

    /* Move history. */
    int start_side;
    int move_count;
    Move moves_hist[MAX_HISTORY];
    char moves_uci[MAX_HISTORY][6];
    char moves_san[MAX_HISTORY][16];
    uint8_t moves_from[MAX_HISTORY];
    uint8_t moves_to[MAX_HISTORY];

    /* Game state. */
    GuiResult result;
    int winner; /* color when checkmate, else -1 */
    bool in_check;
    bool has_last;
    int last_from;
    int last_to;

    /* UI-facing engine state (managed by the SDL front end). */
    bool thinking;
    GuiEngineInfo info;
    char engine_error[256];
    bool engine_timeout;
} GuiGame;

/* Initializes a new game.  human_color is WHITE or BLACK, or -1 to use the
 * side to move of the starting position.  fen may be NULL for the standard
 * initial position.  Returns false and writes err on an invalid FEN. */
bool gui_game_init(GuiGame *g, int human_color, const char *fen,
                   char *err, size_t errsz);

/* Resets to the configured initial position, keeping human color and flip. */
void gui_game_reset(GuiGame *g);
void gui_game_set_human_color(GuiGame *g, int color);
void gui_game_toggle_flip(GuiGame *g);

/* Selection / click handling. */
void gui_game_deselect(GuiGame *g);
void gui_game_select_square(GuiGame *g, int sq);
GuiClickResult gui_game_click_square(GuiGame *g, int sq, Move *out_move);
bool gui_game_promotion_choose(GuiGame *g, int piece_type, Move *out_move);
void gui_game_promotion_cancel(GuiGame *g);

/* Apply a legal move (by the human or by the engine). */
bool gui_game_apply_move(GuiGame *g, Move m);
bool gui_game_apply_uci(GuiGame *g, const char *uci);
void gui_game_refresh_result(GuiGame *g);

/* Undo the last full move, returning to a position where the human is to
 * move.  Returns false when there is no human move to undo. */
bool gui_game_can_undo(const GuiGame *g);
bool gui_game_undo(GuiGame *g);

/* Engine info / errors. */
bool gui_game_parse_info(GuiGame *g, const char *line);
void gui_game_set_engine_error(GuiGame *g, const char *detail, bool timeout);
void gui_game_clear_engine_error(GuiGame *g);

/* Formatting helpers. */
void gui_move_san(Position *pos, Move m, char *out, size_t outsz);
void gui_game_status_text(const GuiGame *g, char *out, size_t outsz);
void gui_game_turn_text(const GuiGame *g, char *out, size_t outsz);
void gui_game_engine_info_text(const GuiGame *g, char *out, size_t outsz);
const char *gui_result_name(GuiResult r);
const char *gui_square_name(int sq, char out[3]);

/* True when the human may click the board right now. */
static inline bool gui_game_human_can_move(const GuiGame *g) {
    return g->result == GUI_RESULT_ONGOING && !g->thinking &&
           !g->promo_active && g->pos.side == g->human_color;
}

#endif /* MINI_CHESS_GUI_LOGIC_H */
