#define _POSIX_C_SOURCE 200809L

/*
 * Unit tests for the GUI logic module (board mapping, clicks, promotion,
 * SAN, draw/mate detection, status text, UCI line parsing) and for the
 * non-blocking UCI engine subprocess wrapper.  No SDL or X server needed.
 */
#include "gui_logic.h"
#include "gui_engine.h"

#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            g_failures++;                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                    \
    } while (0)

#define CHECK_EQ_INT(actual, expected)                                       \
    do {                                                                     \
        long long _a = (long long)(actual);                                  \
        long long _e = (long long)(expected);                                \
        g_checks++;                                                          \
        if (_a != _e) {                                                      \
            g_failures++;                                                    \
            printf("FAIL %s:%d: %s == %lld, expected %lld\n", __FILE__,      \
                   __LINE__, #actual, _a, _e);                               \
        }                                                                    \
    } while (0)

#define CHECK_EQ_STR(actual, expected)                                       \
    do {                                                                     \
        const char *_a = (actual);                                           \
        const char *_e = (expected);                                         \
        g_checks++;                                                          \
        if (strcmp(_a, _e) != 0) {                                           \
            g_failures++;                                                    \
            printf("FAIL %s:%d: %s == \"%s\", expected \"%s\"\n", __FILE__,  \
                   __LINE__, #actual, _a, _e);                               \
        }                                                                    \
    } while (0)

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void sleep_ms(int ms) {
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static bool init_game(GuiGame *g, int human, const char *fen) {
    gui_logic_init();
    char err[160] = "";
    bool ok = gui_game_init(g, human, fen, err, sizeof(err));
    if (!ok) printf("FAIL gui_game_init(%s): %s\n", fen ? fen : "startpos", err);
    return ok;
}

static bool has_legal(const GuiGame *g, int from, int to, int promo_type) {
    for (int i = 0; i < g->selected_count; i++) {
        Move m = g->selected_moves[i];
        if (move_from(m) != from || move_to(m) != to) continue;
        if (promo_type < 0) {
            if (!move_is_promo(m)) return true;
        } else if (move_is_promo(m) && move_promo_type(m) == promo_type) {
            return true;
        }
    }
    return false;
}

static void status_of(const GuiGame *g, char *buf, size_t n) {
    gui_game_status_text(g, buf, n);
}

/* ------------------------------------------------------------------ */

static void test_layout_and_mapping(void) {
    GuiLayout l;
    gui_layout_init(&l);
    CHECK_EQ_INT(l.board.x, GUI_BOARD_X);
    CHECK_EQ_INT(l.board.y, GUI_BOARD_Y);
    CHECK_EQ_INT(l.board.w, 680);
    CHECK_EQ_INT(l.board.h, 680);

    int x, y, w, h;
    /* Normal view: a1 bottom-left, h8 top-right. */
    gui_square_rect(&l, make_square(0, 0), false, &x, &y, &w, &h);
    CHECK_EQ_INT(x, 28);
    CHECK_EQ_INT(y, 40 + 7 * 85);
    CHECK_EQ_INT(w, 85);
    gui_square_rect(&l, make_square(7, 7), false, &x, &y, &w, &h);
    CHECK_EQ_INT(x, 28 + 7 * 85);
    CHECK_EQ_INT(y, 40);
    /* Another sample: e2 (file 4, rank 1). */
    gui_square_rect(&l, make_square(4, 1), false, &x, &y, &w, &h);
    CHECK_EQ_INT(x, 28 + 4 * 85);
    CHECK_EQ_INT(y, 40 + 6 * 85);
    /* Flipped view: a1 top-right, h8 bottom-left. */
    gui_square_rect(&l, make_square(0, 0), true, &x, &y, &w, &h);
    CHECK_EQ_INT(x, 28 + 7 * 85);
    CHECK_EQ_INT(y, 40);
    gui_square_rect(&l, make_square(7, 7), true, &x, &y, &w, &h);
    CHECK_EQ_INT(x, 28);
    CHECK_EQ_INT(y, 40 + 7 * 85);
    gui_square_rect(&l, make_square(4, 1), true, &x, &y, &w, &h);
    CHECK_EQ_INT(x, 28 + 3 * 85);
    CHECK_EQ_INT(y, 40 + 1 * 85);

    for (int flipped = 0; flipped < 2; flipped++) {
        for (int sq = 0; sq < 64; sq++) {
            gui_square_rect(&l, sq, flipped != 0, &x, &y, &w, &h);
            CHECK_EQ_INT(gui_pixel_to_square(&l, flipped != 0, x + w / 2, y + h / 2), sq);
            CHECK_EQ_INT(gui_pixel_to_square(&l, flipped != 0, x, y), sq);
            CHECK_EQ_INT(gui_pixel_to_square(&l, flipped != 0, x + w - 1, y + h - 1), sq);
        }
        /* Corners / outside. */
        if (!flipped) {
            CHECK_EQ_INT(gui_pixel_to_square(&l, false, 28, 40), make_square(0, 7));
            CHECK_EQ_INT(gui_pixel_to_square(&l, false, 28 + 680 - 1, 40 + 680 - 1),
                         make_square(7, 0));
        } else {
            CHECK_EQ_INT(gui_pixel_to_square(&l, true, 28, 40), make_square(7, 0));
            CHECK_EQ_INT(gui_pixel_to_square(&l, true, 28, 40 + 680 - 1), make_square(7, 7));
        }
    }
    CHECK_EQ_INT(gui_pixel_to_square(&l, false, 27, 40), NO_SQUARE);
    CHECK_EQ_INT(gui_pixel_to_square(&l, false, 28, 39), NO_SQUARE);
    CHECK_EQ_INT(gui_pixel_to_square(&l, false, 28 + 680, 40), NO_SQUARE);
    CHECK_EQ_INT(gui_pixel_to_square(&l, false, 28, 40 + 680), NO_SQUARE);
    CHECK_EQ_INT(gui_pixel_to_square(&l, false, 720, 400), NO_SQUARE);

    /* Buttons. */
    CHECK_EQ_INT(gui_hit_button(&l, l.new_game.x + 2, l.new_game.y + 2), GUI_BTN_NEW);
    CHECK_EQ_INT(gui_hit_button(&l, l.undo.x + 2, l.undo.y + 2), GUI_BTN_UNDO);
    CHECK_EQ_INT(gui_hit_button(&l, l.flip.x + 2, l.flip.y + 2), GUI_BTN_FLIP);
    CHECK_EQ_INT(gui_hit_button(&l, l.play_white.x + 10, l.play_white.y + 10), GUI_BTN_WHITE);
    CHECK_EQ_INT(gui_hit_button(&l, l.play_black.x + 10, l.play_black.y + 10), GUI_BTN_BLACK);
    CHECK_EQ_INT(gui_hit_button(&l, l.time_dec.x + 5, l.time_dec.y + 5), GUI_BTN_TIME_DEC);
    CHECK_EQ_INT(gui_hit_button(&l, l.time_inc.x + 5, l.time_inc.y + 5), GUI_BTN_TIME_INC);
    CHECK_EQ_INT(gui_hit_button(&l, 368, 380), GUI_BTN_NONE);
    CHECK_EQ_INT(gui_hit_button(&l, l.status_card.x + 10, l.status_card.y + 10), GUI_BTN_NONE);
    CHECK_EQ_INT(gui_hit_button(&l, 0, 0), GUI_BTN_NONE);
    /* Buttons do not overlap and stay inside the window. */
    const GuiRect *btns[] = {&l.new_game, &l.undo, &l.flip, &l.play_white,
                             &l.play_black, &l.time_dec, &l.time_inc};
    for (size_t i = 0; i < sizeof(btns) / sizeof(btns[0]); i++) {
        CHECK(btns[i]->x >= 0 && btns[i]->y >= 0);
        CHECK(btns[i]->x + btns[i]->w <= GUI_WINDOW_W);
        CHECK(btns[i]->y + btns[i]->h <= GUI_WINDOW_H);
        for (size_t j = i + 1; j < sizeof(btns) / sizeof(btns[0]); j++) {
            bool overlap = !(btns[i]->x + btns[i]->w <= btns[j]->x ||
                             btns[j]->x + btns[j]->w <= btns[i]->x ||
                             btns[i]->y + btns[i]->h <= btns[j]->y ||
                             btns[j]->y + btns[j]->h <= btns[i]->y);
            CHECK(!overlap);
        }
    }
    CHECK_EQ_INT(gui_promo_types[0], QUEEN);
    CHECK_EQ_INT(gui_promo_types[1], ROOK);
    CHECK_EQ_INT(gui_promo_types[2], BISHOP);
    CHECK_EQ_INT(gui_promo_types[3], KNIGHT);

    GuiRect choices[4], card;
    gui_promo_layout(&l, choices, &card);
    CHECK(card.x >= l.board.x && card.x + card.w <= l.board.x + l.board.w);
    CHECK(card.y >= l.board.y && card.y + card.h <= l.board.y + l.board.h);
    for (int i = 0; i < 4; i++) {
        CHECK(gui_rect_contains(&card, choices[i].x, choices[i].y));
        CHECK_EQ_INT(gui_hit_promo(&l, choices[i].x + choices[i].w / 2,
                                   choices[i].y + choices[i].h / 2), i);
    }
    CHECK_EQ_INT(gui_hit_promo(&l, card.x + 2, card.y + 2), -1);
    CHECK_EQ_INT(gui_hit_promo(&l, 10, 10), -1);
}

static void test_uci_parsing(void) {
    GuiEngineInfo info;
    memset(&info, 0, sizeof(info));
    const char *line = "info depth 4 seldepth 10 score cp 10 nodes 5064 "
                       "nps 1012800 time 5 pv b1c3 b8c6 g1f3 g8f6";
    CHECK(gui_parse_info_line(line, WHITE, &info));
    CHECK(info.valid);
    CHECK_EQ_INT(info.depth, 4);
    CHECK_EQ_INT(info.seldepth, 10);
    CHECK(!info.score_is_mate);
    CHECK_EQ_INT(info.score_raw, 10);
    CHECK_EQ_INT(info.score_cp_white, 10);
    CHECK_EQ_INT(info.score_mate_white, 0);
    CHECK_EQ_INT(info.nodes, 5064);
    CHECK_EQ_INT(info.nps, 1012800);
    CHECK_EQ_INT(info.time_ms, 5);
    CHECK_EQ_STR(info.pv, "b1c3 b8c6 g1f3 g8f6");

    CHECK(gui_parse_info_line(line, BLACK, &info));
    CHECK_EQ_INT(info.score_raw, 10);
    CHECK_EQ_INT(info.score_cp_white, -10);

    memset(&info, 0xFF, sizeof(info));
    CHECK(gui_parse_info_line("info depth 3 seldepth 7 score mate 2 nodes 999 "
                              "nps 1200 time 800 pv d8e7 e1f1", WHITE, &info));
    CHECK(info.valid);
    CHECK(info.score_is_mate);
    CHECK_EQ_INT(info.score_mate_white, 2);
    CHECK_EQ_INT(info.score_cp_white, 0);
    CHECK_EQ_INT(info.time_ms, 800);
    CHECK_EQ_STR(info.pv, "d8e7 e1f1");
    CHECK(gui_parse_info_line("info depth 2 score mate -3 nodes 10 time 1", WHITE, &info));
    CHECK(info.score_is_mate);
    CHECK_EQ_INT(info.score_mate_white, -3);
    CHECK(gui_parse_info_line("info depth 2 score mate 3 nodes 10 time 1", BLACK, &info));
    CHECK_EQ_INT(info.score_mate_white, -3);

    CHECK(gui_parse_info_line("info depth 7 score cp -45 nodes 12 nps 34 time 56", WHITE, &info));
    CHECK(!info.score_is_mate);
    CHECK_EQ_INT(info.score_cp_white, -45);
    CHECK_EQ_STR(info.pv, "");
    CHECK(gui_parse_info_line("  info depth 9 score cp 0", WHITE, &info));
    CHECK_EQ_INT(info.depth, 9);
    CHECK_EQ_INT(info.score_cp_white, 0);
    CHECK(gui_parse_info_line("info nodes 123", WHITE, &info));
    CHECK(info.valid);
    CHECK_EQ_INT(info.nodes, 123);

    CHECK(!gui_parse_info_line("info string invalid FEN: bad", WHITE, &info));
    CHECK(!gui_parse_info_line("info string", WHITE, &info));
    CHECK(!gui_parse_info_line("bestmove e2e4", WHITE, &info));
    CHECK(!gui_parse_info_line("hello", WHITE, &info));
    CHECK(!gui_parse_info_line("", WHITE, &info));
    CHECK(!gui_parse_info_line(NULL, WHITE, &info));

    char tok[8] = "";
    CHECK(gui_parse_bestmove_line("bestmove e2e4", tok));
    CHECK_EQ_STR(tok, "e2e4");
    CHECK(gui_parse_bestmove_line("bestmove e7e8q ponder e7e8", tok));
    CHECK_EQ_STR(tok, "e7e8q");
    CHECK(gui_parse_bestmove_line("bestmove 0000", tok));
    CHECK_EQ_STR(tok, "0000");
    CHECK(!gui_parse_bestmove_line("bestmove", tok));
    CHECK(!gui_parse_bestmove_line("bestmove   ", tok));
    CHECK(!gui_parse_bestmove_line("best e2e4", tok));
    CHECK(!gui_parse_bestmove_line("", tok));
    CHECK(!gui_parse_bestmove_line("bestmove e2e4longer", tok));
}

static void test_initial_state(void) {
    GuiGame g;
    CHECK(init_game(&g, -1, NULL));
    CHECK_EQ_INT(g.human_color, WHITE);
    CHECK(!g.flipped);
    CHECK_EQ_INT(g.result, GUI_RESULT_ONGOING);
    CHECK_EQ_INT(g.move_count, 0);
    CHECK(!g.has_last);
    CHECK_EQ_INT(g.selected, NO_SQUARE);
    CHECK(!g.promo_active);
    CHECK(!g.thinking);
    CHECK_EQ_INT(g.pos.side, WHITE);
    char buf[256];
    status_of(&g, buf, sizeof(buf));
    CHECK_EQ_STR(buf, "Your move");
    gui_game_turn_text(&g, buf, sizeof(buf));
    CHECK(strstr(buf, "White to move") != NULL);
    CHECK(strstr(buf, "you are White") != NULL);
    CHECK(!gui_game_can_undo(&g));
    gui_game_engine_info_text(&g, buf, sizeof(buf));
    CHECK_EQ_STR(buf, "Engine idle");
    CHECK_EQ_STR(gui_result_name(g.result), "ongoing");

    CHECK(init_game(&g, BLACK, NULL));
    CHECK_EQ_INT(g.human_color, BLACK);
    CHECK(g.flipped);
    CHECK_EQ_INT(g.pos.side, WHITE);
    CHECK_EQ_INT(g.human_color, BLACK);
    CHECK(!gui_game_human_can_move(&g));

    CHECK(init_game(&g, -1, "rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 1"));
    CHECK_EQ_INT(g.human_color, BLACK);
    CHECK(g.flipped);
    CHECK_EQ_INT(g.pos.side, BLACK);

    CHECK(init_game(&g, -1, "4k3/8/8/8/8/8/8/4K3 w - - 0 1"));
    CHECK_EQ_INT(g.result, GUI_RESULT_DRAW_MATERIAL);
    status_of(&g, buf, sizeof(buf));
    CHECK_EQ_STR(buf, "Draw — insufficient material");
    gui_game_turn_text(&g, buf, sizeof(buf));
    CHECK(strstr(buf, "Game over") != NULL);

    char err[160] = "";
    GuiGame bad;
    CHECK(!gui_game_init(&bad, -1, "not a fen", err, sizeof(err)));
    CHECK(strstr(err, "invalid FEN") != NULL);
    CHECK(!gui_game_init(&bad, -1, "8/8/8/8/8/8/8/8 w - - 0 1", err, sizeof(err)));
    CHECK(strstr(err, "invalid FEN") != NULL);
}

static void test_clicks_and_selection(void) {
    GuiGame g;
    CHECK(init_game(&g, -1, NULL));
    Move out = MOVE_NONE;

    /* Select pawn e2, see its two legal destinations. */
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(4, 1), &out), GUI_CLICK_SELECTED);
    CHECK_EQ_INT(g.selected, make_square(4, 1));
    CHECK_EQ_INT(g.selected_count, 2);
    CHECK(has_legal(&g, make_square(4, 1), make_square(4, 2), -1));
    CHECK(has_legal(&g, make_square(4, 1), make_square(4, 3), -1));
    /* Clicking the same piece deselects. */
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(4, 1), &out), GUI_CLICK_DESELECTED);
    CHECK_EQ_INT(g.selected, NO_SQUARE);
    CHECK_EQ_INT(g.selected_count, 0);

    /* Clicking an enemy piece does nothing; an empty square does nothing. */
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(4, 6), &out), GUI_CLICK_IGNORED);
    CHECK_EQ_INT(g.selected, NO_SQUARE);
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(3, 3), &out), GUI_CLICK_IGNORED);
    CHECK_EQ_INT(g.selected, NO_SQUARE);

    /* Switch selection between own pieces. */
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(6, 0), &out), GUI_CLICK_SELECTED);
    CHECK_EQ_INT(g.selected, make_square(6, 0));
    CHECK_EQ_INT(g.selected_count, 2);
    CHECK(has_legal(&g, make_square(6, 0), make_square(5, 2), -1));
    CHECK(has_legal(&g, make_square(6, 0), make_square(7, 2), -1));
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(1, 0), &out), GUI_CLICK_SWITCHED);
    CHECK_EQ_INT(g.selected, make_square(1, 0));
    CHECK_EQ_INT(g.selected_count, 2);

    /* Clicking an illegal (empty) destination clears the selection. */
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(4, 3), &out), GUI_CLICK_DESELECTED);
    CHECK_EQ_INT(g.selected, NO_SQUARE);

    /* Clicking an enemy piece that is not capturable clears the selection. */
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(4, 1), &out), GUI_CLICK_SELECTED);
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(4, 6), &out), GUI_CLICK_DESELECTED);
    CHECK_EQ_INT(g.selected, NO_SQUARE);

    /* Play e2e4. */
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(4, 1), &out), GUI_CLICK_SELECTED);
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(4, 3), &out), GUI_CLICK_MOVED);
    CHECK_EQ_INT(out, make_move_encoded(make_square(4, 1), make_square(4, 3), MK_DOUBLE));
    CHECK_EQ_INT(g.move_count, 1);
    CHECK_EQ_STR(g.moves_uci[0], "e2e4");
    CHECK_EQ_STR(g.moves_san[0], "e4");
    CHECK_EQ_INT(g.pos.side, BLACK);
    CHECK_EQ_INT(g.selected, NO_SQUARE);
    CHECK(g.has_last);
    CHECK_EQ_INT(g.last_from, make_square(4, 1));
    CHECK_EQ_INT(g.last_to, make_square(4, 3));

    /* It is the engine's turn: human clicks are ignored. */
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(4, 6), &out), GUI_CLICK_IGNORED);
    CHECK_EQ_INT(g.selected, NO_SQUARE);
    /* While thinking, clicks are ignored even if it were the human's turn. */
    g.thinking = true;
    char buf[128];
    status_of(&g, buf, sizeof(buf));
    CHECK_EQ_STR(buf, "Engine thinking…");
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(1, 0), &out), GUI_CLICK_IGNORED);
    g.thinking = false;

    /* Engine replies e7e5. */
    CHECK(gui_game_apply_uci(&g, "e7e5"));
    CHECK_EQ_INT(g.move_count, 2);
    CHECK_EQ_STR(g.moves_uci[1], "e7e5");
    CHECK_EQ_STR(g.moves_san[1], "e5");
    CHECK_EQ_INT(g.pos.side, WHITE);
    CHECK(gui_game_human_can_move(&g));
    CHECK(gui_game_can_undo(&g));

    /* Undo removes the engine reply and the human move. */
    CHECK(gui_game_undo(&g));
    CHECK_EQ_INT(g.move_count, 0);
    CHECK_EQ_INT(g.pos.side, WHITE);
    CHECK(!g.has_last);
    CHECK_EQ_INT(g.result, GUI_RESULT_ONGOING);
    CHECK_EQ_STR(g.moves_uci[0], "");
    CHECK(!gui_game_can_undo(&g));
    CHECK(!gui_game_undo(&g));

    /* Illegal apply. */
    CHECK(!gui_game_apply_uci(&g, "e2e5"));
    CHECK(!gui_game_apply_uci(&g, "zzzz"));
    CHECK_EQ_INT(g.move_count, 0);

    /* Undo immediately after a human move (cancelled engine search). */
    CHECK(gui_game_apply_uci(&g, "d2d4"));
    CHECK_EQ_INT(g.pos.side, BLACK);
    CHECK(gui_game_undo(&g));
    CHECK_EQ_INT(g.move_count, 0);
    CHECK_EQ_INT(g.pos.side, WHITE);

    gui_game_toggle_flip(&g);
    CHECK(g.flipped);
    gui_game_toggle_flip(&g);
    CHECK(!g.flipped);
}

static void test_san(void) {
    GuiGame g;
    /* Opening and castling. */
    CHECK(init_game(&g, -1, NULL));
    CHECK(gui_game_apply_uci(&g, "e2e4"));
    CHECK_EQ_STR(g.moves_san[0], "e4");
    CHECK(gui_game_apply_uci(&g, "e7e5"));
    CHECK_EQ_STR(g.moves_san[1], "e5");
    CHECK(gui_game_apply_uci(&g, "g1f3"));
    CHECK_EQ_STR(g.moves_san[2], "Nf3");
    CHECK(gui_game_apply_uci(&g, "b8c6"));
    CHECK_EQ_STR(g.moves_san[3], "Nc6");
    CHECK(gui_game_apply_uci(&g, "f1c4"));
    CHECK_EQ_STR(g.moves_san[4], "Bc4");
    CHECK(gui_game_apply_uci(&g, "f8c5"));
    CHECK_EQ_STR(g.moves_san[5], "Bc5");

    CHECK(init_game(&g, -1, "r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1"));
    CHECK(gui_game_apply_uci(&g, "e1g1"));
    CHECK_EQ_STR(g.moves_san[0], "O-O");
    CHECK(gui_game_apply_uci(&g, "e8c8"));
    CHECK_EQ_STR(g.moves_san[1], "O-O-O");
    CHECK(init_game(&g, WHITE, "r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1"));
    CHECK(gui_game_apply_uci(&g, "e1c1"));
    CHECK_EQ_STR(g.moves_san[0], "O-O-O");

    /* File and rank disambiguation. */
    CHECK(init_game(&g, WHITE, "4k3/8/8/8/8/5N2/8/1N2K3 w - - 0 1"));
    CHECK(gui_game_apply_uci(&g, "b1d2"));
    CHECK_EQ_STR(g.moves_san[0], "Nbd2");
    CHECK(init_game(&g, WHITE, "4k3/8/8/8/8/5N2/8/1N2K3 w - - 0 1"));
    CHECK(gui_game_apply_uci(&g, "f3d2"));
    CHECK_EQ_STR(g.moves_san[0], "Nfd2");
    CHECK(init_game(&g, WHITE, "4k3/8/8/1N6/8/8/8/1N2K3 w - - 0 1"));
    CHECK(gui_game_apply_uci(&g, "b1a3"));
    CHECK_EQ_STR(g.moves_san[0], "N1a3");
    CHECK(init_game(&g, WHITE, "4k3/8/8/1N6/8/8/8/1N2K3 w - - 0 1"));
    CHECK(gui_game_apply_uci(&g, "b5a3"));
    CHECK_EQ_STR(g.moves_san[0], "N5a3");
    CHECK(init_game(&g, WHITE, "4k3/8/8/8/8/R7/8/R3K3 w - - 0 1"));
    CHECK(gui_game_apply_uci(&g, "a1a2"));
    CHECK_EQ_STR(g.moves_san[0], "R1a2");

    /* Pawn captures, en passant. */
    CHECK(init_game(&g, WHITE, "4k3/8/8/3p4/4P3/8/8/4K3 w - - 0 1"));
    CHECK(gui_game_apply_uci(&g, "e4d5"));
    CHECK_EQ_STR(g.moves_san[0], "exd5");
    CHECK(init_game(&g, WHITE, "4k3/8/8/3pP3/8/8/8/4K3 w - d6 0 1"));
    CHECK(gui_game_apply_uci(&g, "e5d6"));
    CHECK_EQ_STR(g.moves_san[0], "exd6");

    /* Promotions with and without capture/check. */
    const char *promo_fen = "4k3/P7/8/8/8/8/8/4K3 w - - 0 1";
    CHECK(init_game(&g, WHITE, promo_fen));
    CHECK(gui_game_apply_uci(&g, "a7a8q"));
    CHECK_EQ_STR(g.moves_san[0], "a8=Q+");
    CHECK(init_game(&g, WHITE, promo_fen));
    CHECK(gui_game_apply_uci(&g, "a7a8n"));
    CHECK_EQ_STR(g.moves_san[0], "a8=N");
    CHECK(init_game(&g, WHITE, promo_fen));
    CHECK(gui_game_apply_uci(&g, "a7a8r"));
    CHECK_EQ_STR(g.moves_san[0], "a8=R+");
    CHECK(init_game(&g, WHITE, promo_fen));
    CHECK(gui_game_apply_uci(&g, "a7a8b"));
    CHECK_EQ_STR(g.moves_san[0], "a8=B");
    CHECK(init_game(&g, WHITE, "1r2k3/P7/8/8/8/8/8/4K3 w - - 0 1"));
    CHECK(gui_game_apply_uci(&g, "a7b8q"));
    CHECK_EQ_STR(g.moves_san[0], "axb8=Q+");

    /* Check and checkmate suffixes. */
    CHECK(init_game(&g, WHITE, "4k3/8/8/8/8/8/R7/4K3 w - - 0 1"));
    CHECK(gui_game_apply_uci(&g, "a2e2"));
    CHECK_EQ_STR(g.moves_san[0], "Re2+");
    CHECK(init_game(&g, WHITE, NULL));
    CHECK(gui_game_apply_uci(&g, "f2f3"));
    CHECK(gui_game_apply_uci(&g, "e7e5"));
    CHECK(gui_game_apply_uci(&g, "g2g4"));
    CHECK(gui_game_apply_uci(&g, "d8h4"));
    CHECK_EQ_STR(g.moves_san[3], "Qh4#");
    CHECK_EQ_INT(g.result, GUI_RESULT_CHECKMATE);
    CHECK_EQ_INT(g.winner, BLACK);
}

static void test_promotion_flow(void) {
    GuiGame g;
    const char *fen = "4k3/P7/8/8/8/8/8/4K3 w - - 0 1";
    CHECK(init_game(&g, WHITE, fen));
    Move out = MOVE_NONE;

    CHECK_EQ_INT(gui_game_click_square(&g, make_square(0, 6), &out), GUI_CLICK_SELECTED);
    CHECK_EQ_INT(g.selected, make_square(0, 6));
    CHECK_EQ_INT(g.selected_count, 4);
    CHECK(has_legal(&g, make_square(0, 6), make_square(0, 7), QUEEN));
    CHECK(has_legal(&g, make_square(0, 6), make_square(0, 7), ROOK));
    CHECK(has_legal(&g, make_square(0, 6), make_square(0, 7), BISHOP));
    CHECK(has_legal(&g, make_square(0, 6), make_square(0, 7), KNIGHT));

    CHECK_EQ_INT(gui_game_click_square(&g, make_square(0, 7), &out), GUI_CLICK_PROMO);
    CHECK(g.promo_active);
    CHECK_EQ_INT(out, MOVE_NONE);
    CHECK_EQ_INT(g.move_count, 0);
    CHECK_EQ_INT(g.promo_from, make_square(0, 6));
    CHECK_EQ_INT(g.promo_to, make_square(0, 7));
    for (int i = 0; i < 4; i++) {
        CHECK(g.promo_moves[i] != MOVE_NONE);
        CHECK_EQ_INT(move_promo_type(g.promo_moves[i]), gui_promo_types[i]);
    }
    /* Clicks on the board are ignored while the overlay is open. */
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(4, 0), &out), GUI_CLICK_IGNORED);
    CHECK(g.promo_active);

    /* Invalid choice leaves the overlay open. */
    CHECK(!gui_game_promotion_choose(&g, PAWN, &out));
    CHECK(!gui_game_promotion_choose(&g, KING, &out));
    CHECK(g.promo_active);

    /* Cancel keeps the pawn selected. */
    gui_game_promotion_cancel(&g);
    CHECK(!g.promo_active);
    CHECK_EQ_INT(g.move_count, 0);
    CHECK_EQ_INT(g.selected, make_square(0, 6));

    /* Reopen and choose knight. */
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(0, 7), &out), GUI_CLICK_PROMO);
    CHECK(gui_game_promotion_choose(&g, KNIGHT, &out));
    CHECK_EQ_INT(move_promo_type(out), KNIGHT);
    CHECK_EQ_INT(g.move_count, 1);
    CHECK_EQ_STR(g.moves_uci[0], "a7a8n");
    CHECK_EQ_STR(g.moves_san[0], "a8=N");
    CHECK(!g.promo_active);
    CHECK_EQ_INT(g.selected, NO_SQUARE);
    CHECK_EQ_INT(g.pos.side, BLACK);
    CHECK_EQ_INT(g.pos.board[make_square(0, 7)], WN);
    CHECK_EQ_INT(g.pos.board[make_square(0, 6)], EMPTY);
    /* K+N vs K has no mating material, so the GUI announces the draw. */
    CHECK_EQ_INT(g.result, GUI_RESULT_DRAW_MATERIAL);
    CHECK(!gui_game_promotion_choose(&g, QUEEN, &out));

    /* Reset to the configured FEN and choose queen (gives check), then undo. */
    gui_game_reset(&g);
    CHECK_EQ_INT(g.move_count, 0);
    CHECK_EQ_STR(g.moves_uci[0], "");
    CHECK_EQ_INT(g.selected, NO_SQUARE);
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(0, 6), &out), GUI_CLICK_SELECTED);
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(0, 7), &out), GUI_CLICK_PROMO);
    CHECK(gui_game_promotion_choose(&g, QUEEN, &out));
    CHECK_EQ_STR(g.moves_uci[0], "a7a8q");
    CHECK_EQ_STR(g.moves_san[0], "a8=Q+");
    CHECK(g.in_check);
    CHECK(gui_game_can_undo(&g));
    CHECK(gui_game_undo(&g));
    CHECK_EQ_INT(g.move_count, 0);
    CHECK_EQ_INT(g.pos.board[make_square(0, 6)], WP);
    CHECK_EQ_INT(g.pos.board[make_square(0, 7)], EMPTY);
    CHECK_EQ_INT(g.result, GUI_RESULT_ONGOING);

    /* Capture promotion: click a7 then b8, choose rook. */
    CHECK(init_game(&g, WHITE, "1r2k3/P7/8/8/8/8/8/4K3 w - - 0 1"));
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(0, 6), &out), GUI_CLICK_SELECTED);
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(1, 7), &out), GUI_CLICK_PROMO);
    CHECK(g.promo_active);
    CHECK(gui_game_promotion_choose(&g, ROOK, &out));
    CHECK_EQ_STR(g.moves_uci[0], "a7b8r");
    CHECK_EQ_STR(g.moves_san[0], "axb8=R+");
}

static void test_results_and_status(void) {
    GuiGame g;
    char buf[160];

    /* Check! */
    CHECK(init_game(&g, WHITE, "4k3/8/8/8/8/8/4r3/4K3 w - - 0 1"));
    CHECK(g.in_check);
    CHECK_EQ_INT(g.result, GUI_RESULT_ONGOING);
    status_of(&g, buf, sizeof(buf));
    CHECK_EQ_STR(buf, "Check!");
    Move out;
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(4, 0), &out), GUI_CLICK_SELECTED);
    CHECK(g.selected_count >= 2); /* king can escape or capture the rook */
    CHECK(has_legal(&g, make_square(4, 0), make_square(4, 1), -1));

    /* Fool's mate: engine wins when human is White. */
    CHECK(init_game(&g, WHITE, NULL));
    CHECK(gui_game_apply_uci(&g, "f2f3"));
    CHECK(gui_game_apply_uci(&g, "e7e5"));
    CHECK(gui_game_apply_uci(&g, "g2g4"));
    CHECK(gui_game_apply_uci(&g, "d8h4"));
    CHECK_EQ_INT(g.result, GUI_RESULT_CHECKMATE);
    CHECK_EQ_INT(g.winner, BLACK);
    CHECK(g.in_check);
    status_of(&g, buf, sizeof(buf));
    CHECK_EQ_STR(buf, "Checkmate — engine wins");
    gui_game_turn_text(&g, buf, sizeof(buf));
    CHECK(strstr(buf, "Game over") != NULL);
    CHECK(gui_game_can_undo(&g));
    CHECK(gui_game_undo(&g));
    CHECK_EQ_INT(g.move_count, 2);
    CHECK_EQ_INT(g.result, GUI_RESULT_ONGOING);
    CHECK(!g.in_check);
    status_of(&g, buf, sizeof(buf));
    CHECK_EQ_STR(buf, "Your move");

    /* Scholar's mate: human wins. */
    CHECK(init_game(&g, WHITE, NULL));
    const char *scholar[] = {"e2e4", "e7e5", "f1c4", "b8c6", "d1h5", "g8f6", "h5f7"};
    for (size_t i = 0; i < sizeof(scholar) / sizeof(scholar[0]); i++) {
        CHECK(gui_game_apply_uci(&g, scholar[i]));
    }
    CHECK_EQ_INT(g.result, GUI_RESULT_CHECKMATE);
    CHECK_EQ_INT(g.winner, WHITE);
    CHECK_EQ_STR(g.moves_san[6], "Qxf7#");
    status_of(&g, buf, sizeof(buf));
    CHECK_EQ_STR(buf, "Checkmate — you win");
    CHECK(gui_game_can_undo(&g));
    CHECK(gui_game_undo(&g));
    CHECK_EQ_INT(g.move_count, 6);
    CHECK_EQ_INT(g.result, GUI_RESULT_ONGOING);
    /* No moves are accepted after checkmate. */
    CHECK(init_game(&g, WHITE, NULL));
    const char *fools[] = {"f2f3", "e7e5", "g2g4", "d8h4"};
    for (size_t i = 0; i < 4; i++) (void)gui_game_apply_uci(&g, fools[i]);
    CHECK_EQ_INT(g.result, GUI_RESULT_CHECKMATE);
    CHECK(!gui_game_apply_uci(&g, "a2a3"));
    CHECK_EQ_INT(g.selected, NO_SQUARE);
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(0, 1), &out), GUI_CLICK_IGNORED);

    /* Stalemate. */
    CHECK(init_game(&g, BLACK, "7k/5Q2/6K1/8/8/8/8/8 b - - 0 1"));
    CHECK_EQ_INT(g.result, GUI_RESULT_STALEMATE);
    CHECK(!g.in_check);
    CHECK_EQ_INT(g.winner, -1);
    status_of(&g, buf, sizeof(buf));
    CHECK_EQ_STR(buf, "Stalemate — draw");

    /* Insufficient material (K+B vs K). */
    CHECK(init_game(&g, WHITE, "4k3/8/8/8/8/8/2B5/4K3 w - - 0 1"));
    CHECK_EQ_INT(g.result, GUI_RESULT_DRAW_MATERIAL);
    status_of(&g, buf, sizeof(buf));
    CHECK_EQ_STR(buf, "Draw — insufficient material");

    /* Fifty-move rule reached by a quiet rook move. */
    CHECK(init_game(&g, WHITE, "4k3/8/8/8/8/8/8/R3K3 w - - 99 1"));
    CHECK_EQ_INT(g.result, GUI_RESULT_ONGOING);
    CHECK(gui_game_apply_uci(&g, "a1a2"));
    CHECK_EQ_INT(g.pos.halfmove, 100);
    CHECK_EQ_INT(g.result, GUI_RESULT_DRAW_FIFTY);
    status_of(&g, buf, sizeof(buf));
    CHECK_EQ_STR(buf, "Draw — fifty-move rule");

    /* Checkmate takes precedence over the fifty-move rule. */
    CHECK(init_game(&g, WHITE, "6k1/5ppp/8/8/8/8/8/R3K2R w KQ - 99 1"));
    CHECK(gui_game_apply_uci(&g, "a1a8"));
    CHECK_EQ_STR(g.moves_san[0], "Ra8#");
    CHECK_EQ_INT(g.pos.halfmove, 100);
    CHECK_EQ_INT(g.result, GUI_RESULT_CHECKMATE);
    CHECK_EQ_INT(g.winner, WHITE);

    /* Threefold repetition. */
    CHECK(init_game(&g, WHITE, NULL));
    const char *shuffle[] = {"g1f3", "g8f6", "f3g1", "f6g8",
                             "g1f3", "g8f6", "f3g1", "f6g8"};
    for (size_t i = 0; i < 8; i++) CHECK(gui_game_apply_uci(&g, shuffle[i]));
    CHECK_EQ_INT(g.result, GUI_RESULT_DRAW_REPETITION);
    status_of(&g, buf, sizeof(buf));
    CHECK_EQ_STR(buf, "Draw — threefold repetition");
    CHECK_EQ_INT(g.move_count, 8);
    CHECK(gui_game_undo(&g));
    CHECK_EQ_INT(g.move_count, 6);
    CHECK_EQ_INT(g.result, GUI_RESULT_ONGOING);
    CHECK(gui_game_undo(&g));
    CHECK_EQ_INT(g.move_count, 4);
    CHECK_EQ_INT(g.result, GUI_RESULT_ONGOING);
}

static void test_side_selection_and_undo(void) {
    GuiGame g;
    char buf[160];
    Move out;

    /* Play as Black: engine (White) moves first, board is flipped. */
    CHECK(init_game(&g, BLACK, NULL));
    CHECK_EQ_INT(g.human_color, BLACK);
    CHECK(g.flipped);
    CHECK_EQ_INT(g.pos.side, WHITE);
    CHECK(!gui_game_human_can_move(&g));
    CHECK(gui_game_apply_uci(&g, "e2e4"));
    CHECK_EQ_INT(g.pos.side, BLACK);
    CHECK(gui_game_human_can_move(&g));
    CHECK_EQ_STR(g.moves_san[0], "e4");
    CHECK(!gui_game_can_undo(&g));
    CHECK(!gui_game_undo(&g));
    CHECK_EQ_INT(g.move_count, 1);

    CHECK_EQ_INT(gui_game_click_square(&g, make_square(4, 6), &out), GUI_CLICK_SELECTED);
    CHECK_EQ_INT(g.selected, make_square(4, 6));
    CHECK(has_legal(&g, make_square(4, 6), make_square(4, 4), -1));
    CHECK(has_legal(&g, make_square(4, 6), make_square(4, 5), -1));
    CHECK_EQ_INT(gui_game_click_square(&g, make_square(4, 4), &out), GUI_CLICK_MOVED);
    CHECK_EQ_STR(g.moves_san[1], "e5");
    CHECK(gui_game_apply_uci(&g, "g1f3"));
    CHECK_EQ_INT(g.move_count, 3);
    CHECK_EQ_INT(g.pos.side, BLACK);
    status_of(&g, buf, sizeof(buf));
    CHECK_EQ_STR(buf, "Your move");
    /* Undo removes engine reply and human move, keeping the first engine move. */
    CHECK(gui_game_can_undo(&g));
    CHECK(gui_game_undo(&g));
    CHECK_EQ_INT(g.move_count, 1);
    CHECK_EQ_INT(g.pos.side, BLACK);
    CHECK_EQ_STR(g.moves_uci[0], "e2e4");
    CHECK_EQ_STR(g.moves_uci[1], "");
    CHECK(g.has_last);
    CHECK_EQ_INT(g.last_from, make_square(4, 1));
    CHECK_EQ_INT(g.last_to, make_square(4, 3));
    CHECK(!gui_game_can_undo(&g));

    /* Switching human color resets the game and flips the board accordingly. */
    gui_game_set_human_color(&g, WHITE);
    CHECK_EQ_INT(g.human_color, WHITE);
    CHECK(!g.flipped);
    CHECK_EQ_INT(g.move_count, 0);
    CHECK_EQ_INT(g.pos.side, WHITE);
    CHECK(!gui_game_can_undo(&g));

    gui_game_toggle_flip(&g);
    CHECK(g.flipped);
    gui_game_reset(&g);
    CHECK(g.flipped);
    CHECK_EQ_INT(g.human_color, WHITE);
    CHECK_EQ_INT(g.move_count, 0);

    gui_game_set_human_color(&g, BLACK);
    CHECK(g.flipped);
    CHECK_EQ_INT(g.human_color, BLACK);
    gui_game_toggle_flip(&g);
    CHECK(!g.flipped);
    gui_game_reset(&g);
    CHECK(!g.flipped); /* reset keeps the user's current flip preference */

    /* Custom FEN resets back to that FEN. */
    CHECK(init_game(&g, WHITE, "4k3/P7/8/8/8/8/8/4K3 w - - 0 1"));
    CHECK(gui_game_apply_uci(&g, "a7a8q"));
    gui_game_reset(&g);
    CHECK_EQ_INT(g.move_count, 0);
    CHECK_EQ_INT(g.pos.board[make_square(0, 6)], WP);
    CHECK_EQ_INT(g.pos.board[make_square(0, 7)], EMPTY);
    gui_game_set_human_color(&g, BLACK);
    CHECK_EQ_INT(g.human_color, BLACK);
    CHECK(g.flipped);
    CHECK_EQ_INT(g.move_count, 0);
    CHECK_EQ_INT(g.pos.side, WHITE);

    /* Explicit human color override with a FEN. */
    CHECK(init_game(&g, WHITE, "rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 1"));
    CHECK_EQ_INT(g.human_color, WHITE);
    CHECK(!g.flipped);
    CHECK_EQ_INT(g.pos.side, BLACK);
    CHECK(!gui_game_human_can_move(&g));
}

static void test_engine_info_formatting(void) {
    GuiGame g;
    CHECK(init_game(&g, WHITE, NULL));
    CHECK(!gui_game_parse_info(&g, "info string ignored"));
    CHECK(!g.info.valid);
    CHECK(!g.thinking);
    char buf[256];
    gui_game_engine_info_text(&g, buf, sizeof(buf));
    CHECK_EQ_STR(buf, "Engine idle");

    CHECK(gui_game_parse_info(&g,
        "info depth 4 seldepth 10 score cp 10 nodes 5064 nps 1012800 time 5 pv b1c3"));
    CHECK(g.info.valid);
    gui_game_engine_info_text(&g, buf, sizeof(buf));
    CHECK(strstr(buf, "depth 4") != NULL);
    CHECK(strstr(buf, "+0.10") != NULL);
    CHECK(strstr(buf, "5.1k nodes") != NULL);
    CHECK(strstr(buf, "5 ms") != NULL);

    CHECK(gui_game_parse_info(&g,
        "info depth 12 seldepth 20 score cp -123 nodes 1234567 nps 3000000 time 1234 pv e2e4"));
    gui_game_engine_info_text(&g, buf, sizeof(buf));
    CHECK(strstr(buf, "depth 12") != NULL);
    CHECK(strstr(buf, "-1.23") != NULL);
    CHECK(strstr(buf, "1.23M nodes") != NULL);
    CHECK(strstr(buf, "1.2 s") != NULL);

    CHECK(gui_game_parse_info(&g, "info depth 8 score mate 3 nodes 100 time 900"));
    gui_game_engine_info_text(&g, buf, sizeof(buf));
    CHECK(strstr(buf, "M3") != NULL);
    CHECK(strstr(buf, "900 ms") != NULL);

    CHECK(gui_game_parse_info(&g, "info depth 8 score mate -2 nodes 100 time 900"));
    gui_game_engine_info_text(&g, buf, sizeof(buf));
    CHECK(strstr(buf, "-M2") != NULL);

    /* Scores are shown from White's point of view even when Black searched. */
    CHECK(init_game(&g, WHITE, "rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 1"));
    CHECK(gui_game_parse_info(&g, "info depth 6 score cp 35 nodes 1000 time 40"));
    gui_game_engine_info_text(&g, buf, sizeof(buf));
    CHECK(strstr(buf, "-0.35") != NULL);
    CHECK(gui_game_parse_info(&g, "info depth 6 score mate 4 nodes 1000 time 40"));
    gui_game_engine_info_text(&g, buf, sizeof(buf));
    CHECK(strstr(buf, "-M4") != NULL);

    /* Error state takes precedence in the info strip. */
    gui_game_set_engine_error(&g, "engine returned illegal move 'e2e5'", false);
    CHECK(g.thinking == false);
    gui_game_engine_info_text(&g, buf, sizeof(buf));
    CHECK_EQ_STR(buf, "engine returned illegal move 'e2e5'");
    char status[128];
    gui_game_status_text(&g, status, sizeof(status));
    CHECK_EQ_STR(status, "Engine error");
    gui_game_set_engine_error(&g, "engine timed out", true);
    gui_game_status_text(&g, status, sizeof(status));
    CHECK_EQ_STR(status, "Engine timeout");
    gui_game_clear_engine_error(&g);
    CHECK_EQ_INT(g.engine_error[0], 0);
    CHECK(!g.engine_timeout);
    gui_game_status_text(&g, status, sizeof(status));
    CHECK_EQ_STR(status, "Your move");

    gui_game_reset(&g);
    CHECK(!g.info.valid);
    CHECK(!g.thinking);
    gui_game_engine_info_text(&g, buf, sizeof(buf));
    CHECK_EQ_STR(buf, "Engine idle");
    g.thinking = true;
    gui_game_engine_info_text(&g, buf, sizeof(buf));
    CHECK_EQ_STR(buf, "Searching…");
}

/* ------------------------------------------------------------------ */
/* Engine subprocess wrapper                                           */
/* ------------------------------------------------------------------ */

typedef struct {
    int line_count;
    bool got_uciok;
    bool got_readyok;
    bool got_info;
    bool got_bestmove;
    char best[16];
    char last[256];
} LineCollector;

static void collect_line(const char *line, void *ud) {
    LineCollector *c = (LineCollector *)ud;
    c->line_count++;
    snprintf(c->last, sizeof(c->last), "%s", line);
    if (strcmp(line, "uciok") == 0) c->got_uciok = true;
    if (strcmp(line, "readyok") == 0) c->got_readyok = true;
    if (strncmp(line, "info ", 5) == 0) c->got_info = true;
    if (strncmp(line, "bestmove ", 9) == 0) {
        c->got_bestmove = true;
        char tok[8];
        if (gui_parse_bestmove_line(line, tok)) snprintf(c->best, sizeof(c->best), "%s", tok);
    }
}

static const char *engine_path(void) {
    const char *env = getenv("MINI_CHESS_BIN");
    return (env && *env) ? env : "./mini-chess";
}

static void test_engine_wrapper(void) {
    GuiEngine e;
    char err[256] = "";
    gui_engine_init(&e);
    CHECK(gui_engine_start(&e, engine_path(), err, sizeof(err)));
    CHECK(e.pid > 0);
    CHECK(e.alive);
    CHECK(gui_engine_handshake(&e, 5000, err, sizeof(err)));
    CHECK(strstr(e.name, "mini-chess") != NULL);
    CHECK(gui_engine_send(&e, "position startpos moves e2e4"));
    CHECK(gui_engine_send(&e, "go movetime 80"));

    LineCollector col;
    memset(&col, 0, sizeof(col));
    int64_t deadline = now_ms() + 4000;
    while (!col.got_bestmove && now_ms() < deadline) {
        gui_engine_poll(&e, collect_line, &col);
        if (!e.alive) break;
        if (!col.got_bestmove) sleep_ms(2);
    }
    CHECK(col.got_bestmove);
    CHECK(col.got_info);
    CHECK(strlen(col.best) >= 4);
    /* Validate the engine's bestmove with the local rules core. */
    Position pos;
    CHECK(position_startpos(&pos));
    CHECK(apply_uci_move(&pos, "e2e4"));
    CHECK(strcmp(col.best, "0000") != 0);
    CHECK(parse_uci_move(&pos, col.best) != MOVE_NONE);

    pid_t pid = e.pid;
    gui_engine_shutdown(&e, 600);
    CHECK(!e.alive);
    CHECK_EQ_INT(e.pid, -1);
    CHECK_EQ_INT(e.in_fd, -1);
    CHECK_EQ_INT(e.out_fd, -1);
    errno = 0;
    CHECK(kill(pid, 0) != 0 && errno == ESRCH);
    CHECK(!gui_engine_send(&e, "ucinewgame"));
    /* Shutdown is idempotent. */
    gui_engine_shutdown(&e, 10);

    /* Missing engine: graceful failure with a clear error, nothing left. */
    memset(err, 0, sizeof(err));
    gui_engine_init(&e);
    CHECK(!gui_engine_start(&e, "/nonexistent/path/to/mini-chess-engine", err, sizeof(err)));
    CHECK(strstr(err, "could not start engine") != NULL);
    CHECK(strstr(err, "No such file or directory") != NULL);
    CHECK_EQ_INT(e.pid, -1);
    CHECK(!e.alive);
    gui_engine_shutdown(&e, 10);

    /* Default discovery (sibling of binary / ./mini-chess / PATH). */
    memset(err, 0, sizeof(err));
    gui_engine_init(&e);
    CHECK(gui_engine_start(&e, NULL, err, sizeof(err)));
    CHECK(e.pid > 0);
    CHECK(gui_engine_handshake(&e, 5000, err, sizeof(err)));
    gui_engine_shutdown(&e, 500);
    CHECK(!e.alive);
    CHECK_EQ_INT(e.pid, -1);

    /* An executable that exits during the handshake is reported cleanly. */
    if (access("/bin/false", X_OK) == 0) {
        memset(err, 0, sizeof(err));
        gui_engine_init(&e);
        bool started = gui_engine_start(&e, "/bin/false", err, sizeof(err));
        if (started) {
            pid_t fp = e.pid;
            CHECK(!gui_engine_handshake(&e, 1000, err, sizeof(err)));
            CHECK(strstr(err, "exited") != NULL || strstr(err, "handshake") != NULL);
            gui_engine_shutdown(&e, 300);
            CHECK_EQ_INT(e.pid, -1);
            if (fp > 0) {
                errno = 0;
                CHECK(kill(fp, 0) != 0 && errno == ESRCH);
            }
        }
    }

    /* Engine killed in the middle of an infinite search is detected. */
    memset(err, 0, sizeof(err));
    gui_engine_init(&e);
    CHECK(gui_engine_start(&e, engine_path(), err, sizeof(err)));
    CHECK(gui_engine_handshake(&e, 5000, err, sizeof(err)));
    CHECK(gui_engine_send(&e, "position startpos"));
    CHECK(gui_engine_send(&e, "go infinite"));
    sleep_ms(20);
    memset(&col, 0, sizeof(col));
    gui_engine_poll(&e, collect_line, &col);
    pid_t crash_pid = e.pid;
    CHECK(crash_pid > 0);
    CHECK(kill(crash_pid, SIGKILL) == 0);
    deadline = now_ms() + 2000;
    while (e.alive && now_ms() < deadline) {
        gui_engine_poll(&e, collect_line, &col);
        if (e.alive) sleep_ms(2);
    }
    CHECK(!e.alive);
    char text[96];
    gui_engine_exit_text(&e, text, sizeof(text));
    CHECK(strstr(text, "signal 9") != NULL || strstr(text, "closed its output") != NULL);
    gui_engine_shutdown(&e, 300);
    CHECK_EQ_INT(e.pid, -1);
    errno = 0;
    CHECK(kill(crash_pid, 0) != 0 && errno == ESRCH);

    /* Timeout path: a slow search is stopped with gui_engine_kill(). */
    memset(err, 0, sizeof(err));
    gui_engine_init(&e);
    CHECK(gui_engine_start(&e, engine_path(), err, sizeof(err)));
    CHECK(gui_engine_handshake(&e, 5000, err, sizeof(err)));
    CHECK(gui_engine_send(&e, "go infinite"));
    sleep_ms(10);
    pid_t kill_pid = e.pid;
    gui_engine_kill(&e);
    CHECK(!e.alive);
    CHECK_EQ_INT(e.pid, -1);
    errno = 0;
    CHECK(kill(kill_pid, 0) != 0 && errno == ESRCH);
}

int main(void) {
    gui_logic_init();
    test_layout_and_mapping();
    test_uci_parsing();
    test_initial_state();
    test_clicks_and_selection();
    test_san();
    test_promotion_flow();
    test_results_and_status();
    test_side_selection_and_undo();
    test_engine_info_formatting();
    test_engine_wrapper();
    printf("gui_logic_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
