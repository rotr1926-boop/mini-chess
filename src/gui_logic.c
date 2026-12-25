/*
 * mini-chess-gui - pure game/UI logic (no SDL dependency; unit tested).
 */
#include "gui_logic.h"
#include "attacks.h"
#include "zobrist.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const int gui_promo_types[4] = {QUEEN, ROOK, BISHOP, KNIGHT};

void gui_logic_init(void) {
    init_attacks();
    init_zobrist();
}

/* ------------------------------------------------------------------ */
/* Layout and geometry                                                 */
/* ------------------------------------------------------------------ */

void gui_layout_init(GuiLayout *l) {
    memset(l, 0, sizeof(*l));
    l->board = (GuiRect){GUI_BOARD_X, GUI_BOARD_Y, GUI_BOARD_PX, GUI_BOARD_PX};
    l->status_card = (GuiRect){732, 100, 360, 108};
    l->engine_strip = (GuiRect){732, 216, 360, 34};
    l->new_game = (GuiRect){732, 262, 116, 38};
    l->undo = (GuiRect){854, 262, 110, 38};
    l->flip = (GuiRect){970, 262, 122, 38};
    l->play_white = (GuiRect){828, 310, 128, 36};
    l->play_black = (GuiRect){964, 310, 128, 36};
    l->time_dec = (GuiRect){904, 356, 36, 34};
    l->time_value = (GuiRect){946, 356, 106, 34};
    l->time_inc = (GuiRect){1056, 356, 36, 34};
    l->history = (GuiRect){732, 404, 360, 316};
}

bool gui_rect_contains(const GuiRect *r, int px, int py) {
    return px >= r->x && px < r->x + r->w && py >= r->y && py < r->y + r->h;
}

int gui_hit_button(const GuiLayout *l, int px, int py) {
    if (gui_rect_contains(&l->new_game, px, py)) return GUI_BTN_NEW;
    if (gui_rect_contains(&l->undo, px, py)) return GUI_BTN_UNDO;
    if (gui_rect_contains(&l->flip, px, py)) return GUI_BTN_FLIP;
    if (gui_rect_contains(&l->play_white, px, py)) return GUI_BTN_WHITE;
    if (gui_rect_contains(&l->play_black, px, py)) return GUI_BTN_BLACK;
    if (gui_rect_contains(&l->time_dec, px, py)) return GUI_BTN_TIME_DEC;
    if (gui_rect_contains(&l->time_inc, px, py)) return GUI_BTN_TIME_INC;
    return GUI_BTN_NONE;
}

void gui_square_rect(const GuiLayout *l, int sq, bool flipped,
                     int *x, int *y, int *w, int *h) {
    if (sq < 0 || sq > 63) {
        if (x) *x = 0;
        if (y) *y = 0;
        if (w) *w = 0;
        if (h) *h = 0;
        return;
    }
    int file = file_of(sq);
    int rank = rank_of(sq);
    int col = flipped ? 7 - file : file;
    int row = flipped ? rank : 7 - rank;
    if (x) *x = l->board.x + col * GUI_SQ;
    if (y) *y = l->board.y + row * GUI_SQ;
    if (w) *w = GUI_SQ;
    if (h) *h = GUI_SQ;
}

int gui_pixel_to_square(const GuiLayout *l, bool flipped, int px, int py) {
    if (px < l->board.x || py < l->board.y) return NO_SQUARE;
    int dx = px - l->board.x;
    int dy = py - l->board.y;
    if (dx >= GUI_BOARD_PX || dy >= GUI_BOARD_PX) return NO_SQUARE;
    int col = dx / GUI_SQ;
    int row = dy / GUI_SQ;
    int file = flipped ? 7 - col : col;
    int rank = flipped ? row : 7 - row;
    return make_square(file, rank);
}

void gui_promo_layout(const GuiLayout *l, GuiRect choices[4], GuiRect *card) {
    int cw = 404, ch = 148;
    int cx = l->board.x + GUI_BOARD_PX / 2 - cw / 2;
    int cy = l->board.y + GUI_BOARD_PX / 2 - ch / 2;
    if (card) *card = (GuiRect){cx, cy, cw, ch};
    int size = 78, gap = 14;
    int total = 4 * size + 3 * gap;
    int sx = cx + (cw - total) / 2;
    int sy = cy + 56;
    for (int i = 0; i < 4; i++) {
        choices[i] = (GuiRect){sx + i * (size + gap), sy, size, size};
    }
}

int gui_hit_promo(const GuiLayout *l, int px, int py) {
    GuiRect choices[4], card;
    gui_promo_layout(l, choices, &card);
    (void)card;
    for (int i = 0; i < 4; i++) {
        if (gui_rect_contains(&choices[i], px, py)) return i;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* UCI line parsing                                                    */
/* ------------------------------------------------------------------ */

static bool parse_int_token(const char *s, int *out) {
    if (!s || !*s) return false;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0') return false;
    if (v > 2000000000L) v = 2000000000L;
    if (v < -2000000000L) v = -2000000000L;
    *out = (int)v;
    return true;
}

bool gui_parse_info_line(const char *line, int pos_side, GuiEngineInfo *out) {
    if (!line) return false;
    while (*line == ' ' || *line == '\t') line++;
    if (strncmp(line, "info", 4) != 0) return false;
    if (line[4] != ' ' && line[4] != '\t') return false;
    const char *rest = line + 4;
    while (*rest == ' ' || *rest == '\t') rest++;
    if (strncmp(rest, "string", 6) == 0 && (rest[6] == ' ' || rest[6] == '\0')) {
        return false;
    }

    GuiEngineInfo info;
    memset(&info, 0, sizeof(info));
    int depth = 0, seldepth = 0, nodes = 0, nps = 0, time_ms = 0;
    int score = 0;
    bool score_is_mate = false;
    bool got_depth = false, got_score = false, got_nodes = false;
    bool got_time = false, got_nps = false;

    /* Copy the PV verbatim (everything after the " pv " keyword). */
    const char *pv = strstr(line, " pv ");
    if (!pv) {
        const char *t = line;
        while ((t = strchr(t, '\t')) != NULL) {
            if (t[1] == 'p' && t[2] == 'v' && (t[3] == ' ' || t[3] == '\0')) {
                pv = t;
                break;
            }
            t++;
        }
    }
    if (pv) {
        pv++;
        while (*pv == ' ' || *pv == '\t') pv++;
        if (pv[0] == 'p' && pv[1] == 'v' && (pv[2] == ' ' || pv[2] == '\0')) {
            pv += 2;
            while (*pv == ' ' || *pv == '\t') pv++;
            size_t n = strlen(pv);
            while (n > 0 && (pv[n - 1] == ' ' || pv[n - 1] == '\t' ||
                             pv[n - 1] == '\r' || pv[n - 1] == '\n')) {
                n--;
            }
            if (n >= sizeof(info.pv)) n = sizeof(info.pv) - 1;
            memcpy(info.pv, pv, n);
            info.pv[n] = '\0';
        }
    }

    char buf[1024];
    size_t len = strlen(line);
    if (len >= sizeof(buf)) len = sizeof(buf) - 1;
    memcpy(buf, line, len);
    buf[len] = '\0';
    /* Tokenize only up to the PV list so PV moves are never treated as keys. */
    char *pv_tok = strstr(buf, " pv ");
    if (pv_tok) *pv_tok = '\0';

    char *save = NULL;
    char *tok = strtok_r(buf, " \t\r\n", &save);
    if (!tok) return false;
    tok = strtok_r(NULL, " \t\r\n", &save); /* skip "info" */
    while (tok) {
        if (strcmp(tok, "string") == 0) {
            return false;
        } else if (strcmp(tok, "depth") == 0) {
            char *v = strtok_r(NULL, " \t\r\n", &save);
            int x = 0;
            if (parse_int_token(v, &x)) {
                depth = x;
                got_depth = true;
            }
            tok = save;
            continue;
        } else if (strcmp(tok, "seldepth") == 0) {
            char *v = strtok_r(NULL, " \t\r\n", &save);
            int x = 0;
            if (parse_int_token(v, &x)) seldepth = x;
            tok = save;
            continue;
        } else if (strcmp(tok, "score") == 0) {
            char *kind = strtok_r(NULL, " \t\r\n", &save);
            char *v = strtok_r(NULL, " \t\r\n", &save);
            int x = 0;
            if (kind && v && parse_int_token(v, &x)) {
                if (strcmp(kind, "cp") == 0) {
                    score = x;
                    score_is_mate = false;
                    got_score = true;
                } else if (strcmp(kind, "mate") == 0) {
                    score = x;
                    score_is_mate = true;
                    got_score = true;
                }
            }
            tok = save;
            continue;
        } else if (strcmp(tok, "nodes") == 0) {
            char *v = strtok_r(NULL, " \t\r\n", &save);
            int x = 0;
            if (parse_int_token(v, &x) && x >= 0) {
                nodes = x;
                got_nodes = true;
            }
            tok = save;
            continue;
        } else if (strcmp(tok, "nps") == 0) {
            char *v = strtok_r(NULL, " \t\r\n", &save);
            int x = 0;
            if (parse_int_token(v, &x) && x >= 0) {
                nps = x;
                got_nps = true;
            }
            tok = save;
            continue;
        } else if (strcmp(tok, "time") == 0) {
            char *v = strtok_r(NULL, " \t\r\n", &save);
            int x = 0;
            if (parse_int_token(v, &x) && x >= 0) {
                time_ms = x;
                got_time = true;
            }
            tok = save;
            continue;
        } else if (strcmp(tok, "pv") == 0) {
            break;
        }
        tok = strtok_r(NULL, " \t\r\n", &save);
    }

    if (!got_depth && !got_score && !got_nodes && !got_time && !got_nps) {
        return false;
    }

    info.valid = true;
    info.depth = depth;
    info.seldepth = seldepth;
    info.score_is_mate = score_is_mate;
    info.score_raw = score;
    info.score_cp_white = score_is_mate ? 0 : (pos_side == WHITE ? score : -score);
    info.score_mate_white = score_is_mate ? (pos_side == WHITE ? score : -score) : 0;
    info.nodes = (uint64_t)(nodes < 0 ? 0 : nodes);
    info.nps = (uint64_t)(nps < 0 ? 0 : nps);
    info.time_ms = time_ms;
    *out = info;
    return true;
}

bool gui_parse_bestmove_line(const char *line, char out[8]) {
    if (!line) return false;
    while (*line == ' ' || *line == '\t') line++;
    if (strncmp(line, "bestmove", 8) != 0) return false;
    if (line[8] != ' ' && line[8] != '\t') return false;
    line += 8;
    while (*line == ' ' || *line == '\t') line++;
    size_t n = 0;
    while (line[n] && line[n] != ' ' && line[n] != '\t' &&
           line[n] != '\r' && line[n] != '\n') {
        if (n >= 7) return false;
        out[n] = (char)tolower((unsigned char)line[n]);
        n++;
    }
    if (n == 0) return false;
    out[n] = '\0';
    return true;
}

/* ------------------------------------------------------------------ */
/* SAN                                                                 */
/* ------------------------------------------------------------------ */

static void square_text(int sq, char out[3]) {
    out[0] = (char)('a' + file_of(sq));
    out[1] = (char)('1' + rank_of(sq));
    out[2] = '\0';
}

void gui_move_san(Position *pos, Move m, char *out, size_t outsz) {
    static const char piece_letters[6] = {'P', 'N', 'B', 'R', 'Q', 'K'};
    static const char promo_letters[6] = " NBRQ";
    if (!out || outsz == 0) return;
    out[0] = '\0';
    if (m == MOVE_NONE) return;

    int from = move_from(m);
    int to = move_to(m);
    int piece = pos->board[from];
    int type = piece_type(piece);
    char prefix[8] = "";
    size_t plen = 0;

    bool castle = false;
    if (type == KING && abs(file_of(to) - file_of(from)) == 2) {
        snprintf(prefix, sizeof(prefix), "%s",
                 file_of(to) > file_of(from) ? "O-O" : "O-O-O");
        plen = strlen(prefix);
        castle = true;
    } else if (type == PAWN) {
        bool capture = file_of(from) != file_of(to) || move_kind(m) == MK_EP;
        if (capture) {
            prefix[plen++] = (char)('a' + file_of(from));
            prefix[plen++] = 'x';
        }
        prefix[plen] = '\0';
    } else {
        prefix[plen++] = piece_letters[type];
        /* Disambiguation against other legal moves of the same piece type. */
        MoveList list;
        generate_legal_moves(pos, &list);
        bool same_file = false, same_rank = false;
        bool ambiguous = false;
        for (int i = 0; i < list.count; i++) {
            Move pm = list.moves[i];
            int pf = move_from(pm);
            if (pf == from || move_to(pm) != to) continue;
            int pp = pos->board[pf];
            if (pp == EMPTY || piece_type(pp) != type) continue;
            ambiguous = true;
            if (file_of(pf) == file_of(from)) same_file = true;
            if (rank_of(pf) == rank_of(from)) same_rank = true;
        }
        if (ambiguous) {
            if (!same_file) {
                prefix[plen++] = (char)('a' + file_of(from));
            } else if (!same_rank) {
                prefix[plen++] = (char)('1' + rank_of(from));
            } else {
                prefix[plen++] = (char)('a' + file_of(from));
                prefix[plen++] = (char)('1' + rank_of(from));
            }
        }
        bool capture = move_kind(m) == MK_EP || pos->board[to] != EMPTY;
        if (capture) prefix[plen++] = 'x';
        prefix[plen] = '\0';
    }

    char dest[3] = "";
    if (!castle) square_text(to, dest);

    char promo[4] = "";
    if (move_is_promo(m)) {
        int pt = move_promo_type(m);
        if (pt >= KNIGHT && pt <= QUEEN) {
            snprintf(promo, sizeof(promo), "=%c", promo_letters[pt]);
        }
    }

    /* Apply on a scratch copy?  make/unmake on pos restores it exactly, so
     * inspect the resulting position and then undo. */
    make_move(pos, m);
    char suffix[2] = "";
    if (in_check(pos, pos->side)) {
        MoveList replies;
        generate_legal_moves(pos, &replies);
        suffix[0] = replies.count == 0 ? '#' : '+';
        suffix[1] = '\0';
    }
    unmake_move(pos, m);

    snprintf(out, outsz, "%s%s%s%s", prefix, dest, promo, suffix);
}

/* ------------------------------------------------------------------ */
/* Game state                                                          */
/* ------------------------------------------------------------------ */

static void clear_selection(GuiGame *g) {
    g->selected = NO_SQUARE;
    g->selected_count = 0;
}

static void clear_promo(GuiGame *g) {
    g->promo_active = false;
    g->promo_from = NO_SQUARE;
    g->promo_to = NO_SQUARE;
    for (int i = 0; i < 4; i++) g->promo_moves[i] = MOVE_NONE;
}

void gui_game_refresh_result(GuiGame *g) {
    MoveList list;
    generate_legal_moves(&g->pos, &list);
    g->in_check = in_check(&g->pos, g->pos.side);
    g->winner = -1;
    if (list.count == 0) {
        g->result = g->in_check ? GUI_RESULT_CHECKMATE : GUI_RESULT_STALEMATE;
        if (g->in_check) g->winner = g->pos.side ^ 1;
        return;
    }
    if (g->pos.halfmove >= 100) {
        g->result = GUI_RESULT_DRAW_FIFTY;
    } else if (position_is_threefold(&g->pos)) {
        g->result = GUI_RESULT_DRAW_REPETITION;
    } else if (is_insufficient_material(&g->pos)) {
        g->result = GUI_RESULT_DRAW_MATERIAL;
    } else {
        g->result = GUI_RESULT_ONGOING;
    }
}

static void reset_transient(GuiGame *g) {
    clear_selection(g);
    clear_promo(g);
    g->move_count = 0;
    memset(g->moves_hist, 0, sizeof(g->moves_hist));
    memset(g->moves_uci, 0, sizeof(g->moves_uci));
    memset(g->moves_san, 0, sizeof(g->moves_san));
    memset(g->moves_from, 0, sizeof(g->moves_from));
    memset(g->moves_to, 0, sizeof(g->moves_to));
    g->has_last = false;
    g->last_from = NO_SQUARE;
    g->last_to = NO_SQUARE;
    g->winner = -1;
    g->in_check = false;
    g->result = GUI_RESULT_ONGOING;
    g->thinking = false;
    memset(&g->info, 0, sizeof(g->info));
    g->info.valid = false;
    g->engine_error[0] = '\0';
    g->engine_timeout = false;
    g->start_side = g->pos.side;
    gui_game_refresh_result(g);
}

bool gui_game_init(GuiGame *g, int human_color, const char *fen,
                   char *err, size_t errsz) {
    memset(g, 0, sizeof(*g));
    Position pos;
    char ferr[160] = "";
    if (fen && *fen) {
        if (!fen_parse(fen, &pos, ferr, sizeof(ferr))) {
            if (err && errsz) {
                snprintf(err, errsz, "invalid FEN: %s",
                         ferr[0] ? ferr : "parse error");
            }
            return false;
        }
        g->cfg_startpos = false;
    } else {
        if (!position_startpos(&pos)) {
            if (err && errsz) snprintf(err, errsz, "start position unavailable");
            return false;
        }
        g->cfg_startpos = true;
    }
    g->pos = pos;
    fen_generate(&pos, g->start_fen, sizeof(g->start_fen));
    snprintf(g->cfg_fen, sizeof(g->cfg_fen), "%s", g->start_fen);
    if (human_color != WHITE && human_color != BLACK) {
        human_color = pos.side;
    }
    g->human_color = human_color;
    g->flipped = (human_color == BLACK);
    g->selected = NO_SQUARE;
    reset_transient(g);
    return true;
}

void gui_game_reset(GuiGame *g) {
    Position pos;
    if (g->cfg_startpos) {
        if (!position_startpos(&pos)) return;
    } else {
        char ferr[160];
        if (!fen_parse(g->cfg_fen, &pos, ferr, sizeof(ferr))) return;
    }
    g->pos = pos;
    reset_transient(g);
}

void gui_game_set_human_color(GuiGame *g, int color) {
    if (color != WHITE && color != BLACK) return;
    g->human_color = color;
    g->flipped = (color == BLACK);
    gui_game_reset(g);
}

void gui_game_toggle_flip(GuiGame *g) {
    g->flipped = !g->flipped;
}

void gui_game_deselect(GuiGame *g) {
    clear_selection(g);
}

void gui_game_select_square(GuiGame *g, int sq) {
    clear_selection(g);
    if (sq < 0 || sq > 63) return;
    if (g->result != GUI_RESULT_ONGOING || g->promo_active) return;
    if (g->pos.side != g->human_color) return;
    int p = g->pos.board[sq];
    if (p == EMPTY || piece_color(p) != g->human_color) return;

    MoveList list;
    generate_legal_moves(&g->pos, &list);
    int n = 0;
    for (int i = 0; i < list.count; i++) {
        if (move_from(list.moves[i]) == sq && n < (int)(sizeof(g->selected_moves) / sizeof(g->selected_moves[0]))) {
            g->selected_moves[n++] = list.moves[i];
        }
    }
    g->selected = sq;
    g->selected_count = n;
}

GuiClickResult gui_game_click_square(GuiGame *g, int sq, Move *out_move) {
    if (out_move) *out_move = MOVE_NONE;
    if (sq < 0 || sq > 63 || g->promo_active) return GUI_CLICK_IGNORED;
    if (g->result != GUI_RESULT_ONGOING || g->thinking ||
        g->pos.side != g->human_color) {
        return GUI_CLICK_IGNORED;
    }
    int p = g->pos.board[sq];
    if (g->selected == NO_SQUARE) {
        if (p != EMPTY && piece_color(p) == g->human_color) {
            gui_game_select_square(g, sq);
            return GUI_CLICK_SELECTED;
        }
        return GUI_CLICK_IGNORED;
    }
    if (sq == g->selected) {
        clear_selection(g);
        return GUI_CLICK_DESELECTED;
    }

    Move matches[4];
    int n = 0;
    for (int i = 0; i < g->selected_count; i++) {
        if (move_to(g->selected_moves[i]) == sq && n < 4) {
            matches[n++] = g->selected_moves[i];
        }
    }
    if (n == 1) {
        Move m = matches[0];
        if (gui_game_apply_move(g, m)) {
            if (out_move) *out_move = m;
            return GUI_CLICK_MOVED;
        }
        return GUI_CLICK_IGNORED;
    }
    if (n > 1) {
        /* Promotion: collect the four choices in display order Q, R, B, N. */
        clear_promo(g);
        for (int i = 0; i < 4; i++) {
            int want = gui_promo_types[i];
            for (int j = 0; j < n; j++) {
                if (move_is_promo(matches[j]) && move_promo_type(matches[j]) == want) {
                    g->promo_moves[i] = matches[j];
                    break;
                }
            }
        }
        g->promo_active = true;
        g->promo_from = g->selected;
        g->promo_to = sq;
        return GUI_CLICK_PROMO;
    }

    if (p != EMPTY && piece_color(p) == g->human_color) {
        gui_game_select_square(g, sq);
        return GUI_CLICK_SWITCHED;
    }
    clear_selection(g);
    return GUI_CLICK_DESELECTED;
}

bool gui_game_promotion_choose(GuiGame *g, int piece_type, Move *out_move) {
    if (out_move) *out_move = MOVE_NONE;
    if (!g->promo_active) return false;
    for (int i = 0; i < 4; i++) {
        if (gui_promo_types[i] == piece_type && g->promo_moves[i] != MOVE_NONE) {
            Move m = g->promo_moves[i];
            if (gui_game_apply_move(g, m)) {
                if (out_move) *out_move = m;
                return true;
            }
            return false;
        }
    }
    return false;
}

void gui_game_promotion_cancel(GuiGame *g) {
    if (!g->promo_active) return;
    clear_promo(g);
    /* Keep the pawn selected so the player can pick another destination. */
}

bool gui_game_apply_move(GuiGame *g, Move m) {
    if (g->result != GUI_RESULT_ONGOING || m == MOVE_NONE) return false;
    if (g->move_count >= MAX_HISTORY) return false;
    if (!move_is_legal(&g->pos, m)) return false;

    char san[16];
    gui_move_san(&g->pos, m, san, sizeof(san));
    int from = move_from(m);
    int to = move_to(m);
    make_move(&g->pos, m);

    int idx = g->move_count;
    g->moves_hist[idx] = m;
    move_to_uci(m, g->moves_uci[idx]);
    snprintf(g->moves_san[idx], sizeof(g->moves_san[idx]), "%s", san);
    g->moves_from[idx] = (uint8_t)from;
    g->moves_to[idx] = (uint8_t)to;
    g->move_count++;

    g->has_last = true;
    g->last_from = from;
    g->last_to = to;
    clear_promo(g);
    clear_selection(g);
    g->thinking = false;
    gui_game_refresh_result(g);
    return true;
}

bool gui_game_apply_uci(GuiGame *g, const char *uci) {
    Move m = parse_uci_move(&g->pos, uci);
    if (m == MOVE_NONE) return false;
    return gui_game_apply_move(g, m);
}

bool gui_game_can_undo(const GuiGame *g) {
    if (g->move_count <= 0) return false;
    for (int i = 0; i < g->move_count; i++) {
        int mover = (g->start_side + i) & 1;
        if (mover == g->human_color) return true;
    }
    return false;
}

bool gui_game_undo(GuiGame *g) {
    if (!gui_game_can_undo(g)) return false;
    clear_promo(g);
    clear_selection(g);

    /* Pop the most recent move, then keep popping until it is the human's
     * turn again.  This removes one engine reply plus one human move in the
     * normal case, and just the human's mating move after a human checkmate. */
    int idx = --g->move_count;
    unmake_move(&g->pos, g->moves_hist[idx]);
    g->moves_hist[idx] = MOVE_NONE;
    g->moves_uci[idx][0] = '\0';
    g->moves_san[idx][0] = '\0';
    g->moves_from[idx] = 0;
    g->moves_to[idx] = 0;
    while (g->move_count > 0 && g->pos.side != g->human_color) {
        idx = --g->move_count;
        unmake_move(&g->pos, g->moves_hist[idx]);
        g->moves_hist[idx] = MOVE_NONE;
        g->moves_uci[idx][0] = '\0';
        g->moves_san[idx][0] = '\0';
        g->moves_from[idx] = 0;
        g->moves_to[idx] = 0;
    }
    g->has_last = g->move_count > 0;
    if (g->has_last) {
        g->last_from = g->moves_from[g->move_count - 1];
        g->last_to = g->moves_to[g->move_count - 1];
    } else {
        g->last_from = NO_SQUARE;
        g->last_to = NO_SQUARE;
    }
    g->thinking = false;
    g->info.valid = false;
    g->winner = -1;
    gui_game_refresh_result(g);
    return true;
}

bool gui_game_parse_info(GuiGame *g, const char *line) {
    GuiEngineInfo info;
    if (!gui_parse_info_line(line, g->pos.side, &info)) return false;
    g->info = info;
    return true;
}

void gui_game_set_engine_error(GuiGame *g, const char *detail, bool timeout) {
    snprintf(g->engine_error, sizeof(g->engine_error), "%s",
             detail && *detail ? detail : "engine error");
    g->engine_timeout = timeout;
    g->thinking = false;
}

void gui_game_clear_engine_error(GuiGame *g) {
    g->engine_error[0] = '\0';
    g->engine_timeout = false;
}

/* ------------------------------------------------------------------ */
/* Text formatting                                                     */
/* ------------------------------------------------------------------ */

void gui_game_status_text(const GuiGame *g, char *out, size_t outsz) {
    const char *s = "Your move";
    if (g->engine_error[0]) {
        s = g->engine_timeout ? "Engine timeout" : "Engine error";
    } else if (g->thinking) {
        s = "Engine thinking…";
    } else {
        switch (g->result) {
        case GUI_RESULT_CHECKMATE:
            s = (g->winner == g->human_color) ? "Checkmate — you win"
                                              : "Checkmate — engine wins";
            break;
        case GUI_RESULT_STALEMATE:
            s = "Stalemate — draw";
            break;
        case GUI_RESULT_DRAW_FIFTY:
            s = "Draw — fifty-move rule";
            break;
        case GUI_RESULT_DRAW_REPETITION:
            s = "Draw — threefold repetition";
            break;
        case GUI_RESULT_DRAW_MATERIAL:
            s = "Draw — insufficient material";
            break;
        case GUI_RESULT_ONGOING:
        default:
            s = g->in_check ? "Check!" : "Your move";
            break;
        }
    }
    snprintf(out, outsz, "%s", s);
}

void gui_game_turn_text(const GuiGame *g, char *out, size_t outsz) {
    const char *human = g->human_color == WHITE ? "White" : "Black";
    if (g->result != GUI_RESULT_ONGOING) {
        snprintf(out, outsz, "Game over  ·  you are %s", human);
    } else {
        const char *side = g->pos.side == WHITE ? "White" : "Black";
        snprintf(out, outsz, "%s to move  ·  you are %s", side, human);
    }
}

static void format_nodes(uint64_t nodes, char *out, size_t outsz) {
    if (nodes >= 1000000000ULL) {
        snprintf(out, outsz, "%.2fB", (double)nodes / 1e9);
    } else if (nodes >= 1000000ULL) {
        snprintf(out, outsz, "%.2fM", (double)nodes / 1e6);
    } else if (nodes >= 1000ULL) {
        snprintf(out, outsz, "%.1fk", (double)nodes / 1e3);
    } else {
        snprintf(out, outsz, "%llu", (unsigned long long)nodes);
    }
}

void gui_game_engine_info_text(const GuiGame *g, char *out, size_t outsz) {
    if (g->engine_error[0]) {
        snprintf(out, outsz, "%s", g->engine_error);
        return;
    }
    if (!g->info.valid) {
        snprintf(out, outsz, "%s", g->thinking ? "Searching…" : "Engine idle");
        return;
    }
    char score[32];
    if (g->info.score_is_mate) {
        int m = g->info.score_mate_white;
        if (m > 0) snprintf(score, sizeof(score), "M%d", m);
        else if (m < 0) snprintf(score, sizeof(score), "-M%d", -m);
        else snprintf(score, sizeof(score), "M0");
    } else {
        int cp = g->info.score_cp_white;
        if (cp > 0) snprintf(score, sizeof(score), "+%.2f", (double)cp / 100.0);
        else if (cp < 0) snprintf(score, sizeof(score), "-%.2f", (double)-cp / 100.0);
        else snprintf(score, sizeof(score), "0.00");
    }
    char nodes[32];
    format_nodes(g->info.nodes, nodes, sizeof(nodes));
    char tm[32];
    if (g->info.time_ms >= 1000) {
        snprintf(tm, sizeof(tm), "%.1f s", (double)g->info.time_ms / 1000.0);
    } else {
        snprintf(tm, sizeof(tm), "%d ms", g->info.time_ms);
    }
    snprintf(out, outsz, "depth %d  ·  %s  ·  %s nodes  ·  %s",
             g->info.depth, score, nodes, tm);
}

const char *gui_result_name(GuiResult r) {
    switch (r) {
    case GUI_RESULT_ONGOING: return "ongoing";
    case GUI_RESULT_CHECKMATE: return "checkmate";
    case GUI_RESULT_STALEMATE: return "stalemate";
    case GUI_RESULT_DRAW_FIFTY: return "fifty";
    case GUI_RESULT_DRAW_REPETITION: return "repetition";
    case GUI_RESULT_DRAW_MATERIAL: return "material";
    default: return "unknown";
    }
}

const char *gui_square_name(int sq, char out[3]) {
    if (sq < 0 || sq > 63) {
        out[0] = '-';
        out[1] = '\0';
        return out;
    }
    out[0] = (char)('a' + file_of(sq));
    out[1] = (char)('1' + rank_of(sq));
    out[2] = '\0';
    return out;
}
