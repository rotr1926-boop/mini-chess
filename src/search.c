#define _POSIX_C_SOURCE 200809L

/*
 * Iterative-deepening negamax alpha-beta search.
 *
 * Features: transposition table cutoffs with mate-score adjustment, PVS,
 * quiescence search (captures, promotions, checks answered with all evasions,
 * delta pruning), MVV-LVA/promotion/2-killer/history move ordering, null-move
 * pruning (guarded against pawn/minor endgames and check), check extensions,
 * late move reductions (non-PV quiet moves only), and draw detection for the
 * fifty-move rule, repetition and insufficient material.
 *
 * Search runs in one worker thread.  The only external interruption is the
 * atomic stop flag in SearchLimits (plus optional time/node limits), checked
 * on every node (stop/nodes) and periodically (time).
 */
#include "search.h"
#include "movegen.h"
#include "eval.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_EXTRA_PLY 8

static const int SIMPLE_VAL[6] = {1, 3, 3, 5, 9, 0};       /* ordering */
static const int PIECE_VAL[6] = {100, 300, 300, 500, 900, 0}; /* centipawns */

typedef struct {
    Move move;
    int score;
} RootEntry;

typedef struct {
    SearchLimits limits;
    atomic_bool *ext_stop;
    int64_t start_ms;
    uint64_t nodes;
    int seldepth;
    int root_depth;
    int ext_limit;
    bool stopped;
    bool silent;

    Move pv[MAX_PLY][MAX_PLY];
    int pv_len[MAX_PLY];
    Move killers[MAX_PLY][2];
    int history[2][64][64];
    RootEntry roots[MAX_MOVES];
    int root_count;
} SearchCtx;

static SearchOutputFn g_output = NULL;

static void default_output(const char *line) {
    fputs(line, stdout);
    fflush(stdout);
}

void search_set_output(SearchOutputFn fn) {
    g_output = fn ? fn : default_output;
}

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool check_abort(SearchCtx *ctx, bool check_time_now) {
    if (ctx->stopped) {
        return true;
    }
    if (ctx->ext_stop &&
        atomic_load_explicit(ctx->ext_stop, memory_order_relaxed)) {
        ctx->stopped = true;
        return true;
    }
    if (ctx->limits.nodes_limit && ctx->nodes >= ctx->limits.nodes_limit) {
        ctx->stopped = true;
        return true;
    }
    if (ctx->limits.hard_time_ms >= 0 &&
        (check_time_now || (ctx->nodes & 1023) == 0)) {
        if (now_ms() - ctx->start_ms >= ctx->limits.hard_time_ms) {
            ctx->stopped = true;
            return true;
        }
    }
    return false;
}

static int non_pawn_material_value(const Position *pos, int color) {
    int value = 0;
    for (int t = KNIGHT; t <= QUEEN; t++) {
        value += popcount64(pos->bb[make_piece(color, t)]) * PIECE_VAL[t];
    }
    return value;
}

static bool has_legal_move(Position *pos) {
    MoveList list;
    generate_moves(pos, &list);
    int side = pos->side;
    for (int i = 0; i < list.count; i++) {
        Move m = list.moves[i];
        make_move(pos, m);
        bool ok = !is_square_attacked(pos, pos->king_sq[side], pos->side);
        unmake_move(pos, m);
        if (ok) {
            return true;
        }
    }
    return false;
}

static void emit_info(const SearchCtx *ctx, int depth, int score, int seldepth,
                      uint64_t nodes, int64_t time_ms, const Move *pv, int pv_len) {
    if (ctx->silent || !g_output) {
        return;
    }
    char scorebuf[32];
    if (score >= MATE - MAX_PLY) {
        snprintf(scorebuf, sizeof(scorebuf), "mate %d", (MATE - score + 1) / 2);
    } else if (score <= -MATE + MAX_PLY) {
        snprintf(scorebuf, sizeof(scorebuf), "mate %d", -((MATE + score) / 2));
    } else {
        snprintf(scorebuf, sizeof(scorebuf), "cp %d", score);
    }
    uint64_t denom = time_ms > 0 ? (uint64_t)time_ms : 1;
    uint64_t nps = nodes * 1000ULL / denom;

    char line[2048];
    int len = snprintf(line, sizeof(line),
                       "info depth %d seldepth %d score %s nodes %llu nps %llu time %lld",
                       depth, seldepth, scorebuf, (unsigned long long)nodes,
                       (unsigned long long)nps, (long long)time_ms);
    if (len < 0) {
        return;
    }
    if (len > (int)sizeof(line) - 2) {
        len = (int)sizeof(line) - 2;
    }
    if (pv && pv_len > 0) {
        int w = snprintf(line + len, sizeof(line) - (size_t)len, " pv");
        if (w > 0) {
            len += w;
        }
        for (int i = 0; i < pv_len && i < MAX_PLY; i++) {
            char uci[8];
            move_to_uci(pv[i], uci);
            if (len >= (int)sizeof(line) - 8) {
                break;
            }
            w = snprintf(line + len, sizeof(line) - (size_t)len, " %s", uci);
            if (w <= 0 || len + w >= (int)sizeof(line) - 1) {
                break;
            }
            len += w;
        }
    }
    if (len < (int)sizeof(line) - 1) {
        line[len++] = '\n';
        line[len] = '\0';
    }
    g_output(line);
}

/* Quiescence search.  In check we search every legal evasion (and detect
 * checkmate); otherwise we use a stand-pat cutoff and search captures and
 * promotions only, with delta pruning of clearly insufficient captures. */
static int qsearch(SearchCtx *ctx, Position *pos, int alpha, int beta, int ply) {
    if (ply >= MAX_PLY - 2) {
        return evaluate(pos);
    }
    if (check_abort(ctx, false)) {
        return 0;
    }
    ctx->nodes++;
    if (ply > ctx->seldepth) {
        ctx->seldepth = ply;
    }

    int us = pos->side;
    bool in_check = is_square_attacked(pos, pos->king_sq[us], us ^ 1);
    bool draw_rule = (pos->halfmove >= 100) || position_is_repetition(pos);

    if (in_check) {
        if (draw_rule) {
            /* Checkmate on the 100th halfmove / a repeated position takes
             * precedence over the draw claim. */
            if (has_legal_move(pos)) {
                return 0;
            }
            return -MATE + ply;
        }
        if (is_insufficient_material(pos)) {
            return 0;
        }
        MoveList list;
        generate_moves(pos, &list);
        int best = -MATE + ply;
        bool any = false;
        for (int i = 0; i < list.count; i++) {
            Move m = list.moves[i];
            make_move(pos, m);
            if (is_square_attacked(pos, pos->king_sq[us], pos->side)) {
                unmake_move(pos, m);
                continue;
            }
            any = true;
            int score = -qsearch(ctx, pos, -beta, -alpha, ply + 1);
            unmake_move(pos, m);
            if (ctx->stopped) {
                return 0;
            }
            if (score > best) {
                best = score;
            }
            if (score > alpha) {
                alpha = score;
            }
            if (alpha >= beta) {
                break;
            }
        }
        return any ? best : (-MATE + ply);
    }

    if (draw_rule || is_insufficient_material(pos)) {
        return 0;
    }

    int stand_pat = evaluate(pos);
    if (stand_pat >= beta) {
        return stand_pat;
    }
    int best = stand_pat;
    if (stand_pat > alpha) {
        alpha = stand_pat;
    }

    MoveList list;
    generate_captures(pos, &list);
    int n = list.count;
    int mscores[MAX_MOVES];
    for (int i = 0; i < n; i++) {
        Move m = list.moves[i];
        int s = 0;
        if (move_is_promo(m)) {
            s += 500000 + move_promo_type(m) * 100;
        }
        if (move_is_capture(pos, m)) {
            int victim = (move_kind(m) == MK_EP)
                             ? PAWN
                             : piece_type(pos->board[move_to(m)]);
            int attacker = piece_type(pos->board[move_from(m)]);
            s += 1000000 + PIECE_VAL[victim] * 16 - PIECE_VAL[attacker];
        }
        mscores[i] = s;
    }
    for (int i = 0; i < n; i++) {
        int best_j = i;
        for (int j = i + 1; j < n; j++) {
            if (mscores[j] > mscores[best_j]) {
                best_j = j;
            }
        }
        if (best_j != i) {
            Move tm = list.moves[i];
            list.moves[i] = list.moves[best_j];
            list.moves[best_j] = tm;
            int ts = mscores[i];
            mscores[i] = mscores[best_j];
            mscores[best_j] = ts;
        }
        Move m = list.moves[i];
        bool promo = move_is_promo(m);
        if (!promo && alpha < MATE_IN_MAX && alpha > -MATE_IN_MAX) {
            int victim = (move_kind(m) == MK_EP)
                             ? PAWN
                             : piece_type(pos->board[move_to(m)]);
            if (stand_pat + PIECE_VAL[victim] + 200 < alpha) {
                continue; /* delta pruning: this capture cannot raise alpha */
            }
        }
        make_move(pos, m);
        if (is_square_attacked(pos, pos->king_sq[us], pos->side)) {
            unmake_move(pos, m);
            continue;
        }
        int score = -qsearch(ctx, pos, -beta, -alpha, ply + 1);
        unmake_move(pos, m);
        if (ctx->stopped) {
            return 0;
        }
        if (score > best) {
            best = score;
        }
        if (score > alpha) {
            alpha = score;
        }
        if (alpha >= beta) {
            break;
        }
    }
    return best;
}

static int negamax(SearchCtx *ctx, Position *pos, int depth, int alpha, int beta,
                   int ply, bool is_pv) {
    if (ply >= MAX_PLY - 2) {
        return evaluate(pos);
    }
    ctx->pv_len[ply] = 0;
    if (depth <= 0) {
        return qsearch(ctx, pos, alpha, beta, ply);
    }
    if (check_abort(ctx, false)) {
        return 0;
    }
    ctx->nodes++;
    if (ply > ctx->seldepth) {
        ctx->seldepth = ply;
    }

    int us = pos->side;
    bool in_check = is_square_attacked(pos, pos->king_sq[us], us ^ 1);

    if (pos->halfmove >= 100 || position_is_repetition(pos)) {
        if (in_check && !has_legal_move(pos)) {
            return -MATE + ply; /* checkmate beats a draw claim */
        }
        return 0;
    }
    if (is_insufficient_material(pos)) {
        return 0;
    }

    /* Check extension, capped by the iteration's extension ply limit. */
    if (in_check && ply < ctx->ext_limit) {
        depth++;
    }

    Move tt_move = MOVE_NONE;
    TTData tte;
    if (tt_probe(&g_tt, pos->key, ply, &tte)) {
        tt_move = tte.move;
        if (tte.depth >= depth) {
            int sc = tte.score;
            if (tte.flag == TT_EXACT) {
                return sc;
            }
            if (tte.flag == TT_LOWER && sc >= beta) {
                return sc;
            }
            if (tte.flag == TT_UPPER && sc <= alpha) {
                return sc;
            }
        }
    }

    /* Null-move pruning: only outside the PV, not in check, with a guard that
     * requires substantial non-pawn material (avoids zugzwang endgames). */
    if (!is_pv && !in_check && depth >= 4 &&
        beta > -MATE_IN_MAX && beta < MATE_IN_MAX &&
        non_pawn_material_value(pos, us) >= 500) {
        int static_eval = evaluate(pos);
        if (static_eval >= beta) {
            int R = 2 + (depth >= 7 ? 1 : 0);
            make_null_move(pos);
            int score = -negamax(ctx, pos, depth - 1 - R, -beta, -beta + 1,
                                 ply + 1, false);
            unmake_null_move(pos);
            if (ctx->stopped) {
                return 0;
            }
            if (score >= beta) {
                return beta;
            }
        }
    }

    MoveList list;
    generate_moves(pos, &list);
    int n = list.count;
    int scores[MAX_MOVES];
    for (int i = 0; i < n; i++) {
        Move m = list.moves[i];
        int s;
        if (m == tt_move) {
            s = 10000000;
        } else {
            bool cap = move_is_capture(pos, m);
            bool promo = move_is_promo(m);
            if (cap || promo) {
                s = 1000000;
                if (promo) {
                    s += 400000 + move_promo_type(m) * 100;
                }
                if (cap) {
                    int victim = (move_kind(m) == MK_EP)
                                     ? PAWN
                                     : piece_type(pos->board[move_to(m)]);
                    int attacker = piece_type(pos->board[move_from(m)]);
                    s += SIMPLE_VAL[victim] * 16 - SIMPLE_VAL[attacker];
                }
            } else if (m == ctx->killers[ply][0]) {
                s = 900000;
            } else if (m == ctx->killers[ply][1]) {
                s = 800000;
            } else {
                s = ctx->history[us][move_from(m)][move_to(m)];
                if (s > 700000) {
                    s = 700000;
                }
            }
        }
        scores[i] = s;
    }

    int best_score = -INF;
    Move best_move = MOVE_NONE;
    int orig_alpha = alpha;
    int legal_count = 0;

    for (int i = 0; i < n; i++) {
        int best_j = i;
        for (int j = i + 1; j < n; j++) {
            if (scores[j] > scores[best_j]) {
                best_j = j;
            }
        }
        if (best_j != i) {
            Move tm = list.moves[i];
            list.moves[i] = list.moves[best_j];
            list.moves[best_j] = tm;
            int ts = scores[i];
            scores[i] = scores[best_j];
            scores[best_j] = ts;
        }
        Move m = list.moves[i];
        bool is_capture = move_is_capture(pos, m);
        bool is_promo = move_is_promo(m);
        bool is_castle = move_kind(m) == MK_CASTLE;
        bool quiet = !is_capture && !is_promo && !is_castle;

        make_move(pos, m);
        if (is_square_attacked(pos, pos->king_sq[us], pos->side)) {
            unmake_move(pos, m);
            continue;
        }
        bool first = (legal_count == 0);
        legal_count++;

        int score;
        if (first) {
            score = -negamax(ctx, pos, depth - 1, -beta, -alpha, ply + 1, is_pv);
        } else {
            int red = 0;
            if (depth >= 3 && quiet && legal_count > 4 && !in_check && !is_pv) {
                red = 1;
                if (legal_count > 8) red++;
                if (depth >= 6) red++;
                if (red > depth - 2) red = depth - 2;
                if (red < 0) red = 0;
            }
            score = -negamax(ctx, pos, depth - 1 - red, -alpha - 1, -alpha,
                             ply + 1, false);
            if (!ctx->stopped && red > 0 && score > alpha) {
                score = -negamax(ctx, pos, depth - 1, -alpha - 1, -alpha,
                                 ply + 1, false);
            }
            if (!ctx->stopped && score > alpha && score < beta) {
                score = -negamax(ctx, pos, depth - 1, -beta, -alpha,
                                 ply + 1, is_pv);
            }
        }
        unmake_move(pos, m);
        if (ctx->stopped) {
            return 0;
        }
        if (score > best_score) {
            best_score = score;
            best_move = m;
        }
        if (score > alpha) {
            alpha = score;
            ctx->pv[ply][0] = m;
            int child_len = ctx->pv_len[ply + 1];
            if (child_len > MAX_PLY - 1) {
                child_len = MAX_PLY - 1;
            }
            for (int k = 0; k < child_len; k++) {
                ctx->pv[ply][1 + k] = ctx->pv[ply + 1][k];
            }
            ctx->pv_len[ply] = 1 + child_len;
            if (score >= beta) {
                if (quiet) {
                    if (ctx->killers[ply][0] != m) {
                        ctx->killers[ply][1] = ctx->killers[ply][0];
                        ctx->killers[ply][0] = m;
                    }
                    int *h = &ctx->history[us][move_from(m)][move_to(m)];
                    *h += depth * depth;
                    if (*h > 700000) {
                        *h = 700000;
                    }
                }
                break;
            }
        }
    }

    if (legal_count == 0) {
        int sc = in_check ? (-MATE + ply) : 0;
        if (!ctx->stopped) {
            tt_store(&g_tt, pos->key, depth, sc, TT_EXACT, MOVE_NONE, ply);
        }
        return sc;
    }

    if (!ctx->stopped) {
        int flag;
        if (best_score >= beta) {
            flag = TT_LOWER;
        } else if (best_score <= orig_alpha) {
            flag = TT_UPPER;
        } else {
            flag = TT_EXACT;
        }
        if (best_move == MOVE_NONE) {
            best_move = tt_move;
        }
        tt_store(&g_tt, pos->key, depth, best_score, flag, best_move, ply);
    }
    return best_score;
}

void search_start(Position *pos, const SearchLimits *limits, SearchResult *result) {
    memset(result, 0, sizeof(*result));
    result->best_move = MOVE_NONE;
    result->score = 0;
    result->depth = 0;
    result->seldepth = 0;
    result->nodes = 0;
    result->time_ms = 0;

    SearchCtx *ctx = calloc(1, sizeof(SearchCtx));
    if (!ctx) {
        return;
    }
    ctx->limits = *limits;
    if (ctx->limits.max_depth < 1) {
        ctx->limits.max_depth = 1;
    }
    if (ctx->limits.max_depth > MAX_SEARCH_DEPTH) {
        ctx->limits.max_depth = MAX_SEARCH_DEPTH;
    }
    ctx->ext_stop = limits->stop;
    ctx->silent = limits->silent;
    ctx->start_ms = now_ms();
    tt_new_search(&g_tt);

    MoveList legal;
    generate_legal_moves(pos, &legal);
    if (legal.count == 0) {
        bool check = in_check(pos, pos->side);
        result->best_move = MOVE_NONE;
        result->score = check ? -MATE : 0;
        result->time_ms = now_ms() - ctx->start_ms;
        emit_info(ctx, 0, result->score, 0, 0, result->time_ms, NULL, 0);
        free(ctx);
        return;
    }

    ctx->root_count = legal.count;
    for (int i = 0; i < legal.count; i++) {
        ctx->roots[i].move = legal.moves[i];
        ctx->roots[i].score = 0;
    }
    result->best_move = ctx->roots[0].move;

    /* A root position that is already a draw under our search rules still
     * returns a legal move, with score 0. */
    if (pos->halfmove >= 100 || position_is_repetition(pos) ||
        is_insufficient_material(pos)) {
        Move pv = ctx->roots[0].move;
        result->score = 0;
        result->time_ms = now_ms() - ctx->start_ms;
        emit_info(ctx, 0, 0, 0, 0, result->time_ms, &pv, 1);
        free(ctx);
        return;
    }

    for (int depth = 1; depth <= ctx->limits.max_depth; depth++) {
        ctx->root_depth = depth;
        int ext = depth * 2 + MAX_EXTRA_PLY;
        if (ext > MAX_PLY - 8) {
            ext = MAX_PLY - 8;
        }
        ctx->ext_limit = ext;
        if (check_abort(ctx, true)) {
            break;
        }

        int alpha = -INF;
        int beta = INF;
        int iter_best_score = -INF;
        Move iter_pv[MAX_PLY];
        int iter_pv_len = 0;
        bool completed = true;

        for (int i = 0; i < ctx->root_count; i++) {
            if (check_abort(ctx, true)) {
                completed = false;
                break;
            }
            Move m = ctx->roots[i].move;
            make_move(pos, m);
            int score;
            if (i == 0) {
                score = -negamax(ctx, pos, depth - 1, -beta, -alpha, 1, true);
            } else {
                score = -negamax(ctx, pos, depth - 1, -alpha - 1, -alpha, 1, false);
                if (!ctx->stopped && score > alpha) {
                    score = -negamax(ctx, pos, depth - 1, -beta, -alpha, 1, true);
                }
            }
            Move child_pv[MAX_PLY];
            int child_len = 0;
            if (!ctx->stopped) {
                child_len = ctx->pv_len[1];
                if (child_len > MAX_PLY - 1) {
                    child_len = MAX_PLY - 1;
                }
                for (int k = 0; k < child_len; k++) {
                    child_pv[k] = ctx->pv[1][k];
                }
            }
            unmake_move(pos, m);
            if (ctx->stopped) {
                completed = false;
                break;
            }
            ctx->roots[i].score = score;
            if (score > iter_best_score) {
                iter_best_score = score;
            }
            if (score > alpha) {
                alpha = score;
                iter_pv[0] = m;
                for (int k = 0; k < child_len; k++) {
                    iter_pv[1 + k] = child_pv[k];
                }
                iter_pv_len = 1 + child_len;
            }
        }

        if (!completed || ctx->stopped) {
            break;
        }

        /* Stable insertion sort descending by score; the best move (ties
         * keep earlier order) moves to the front for the next iteration. */
        for (int i = 1; i < ctx->root_count; i++) {
            RootEntry key = ctx->roots[i];
            int j = i - 1;
            while (j >= 0 && ctx->roots[j].score < key.score) {
                ctx->roots[j + 1] = ctx->roots[j];
                j--;
            }
            ctx->roots[j + 1] = key;
        }

        result->best_move = ctx->roots[0].move;
        result->score = iter_best_score;
        result->depth = depth;
        result->seldepth = ctx->seldepth;
        result->nodes = ctx->nodes;
        result->time_ms = now_ms() - ctx->start_ms;
        emit_info(ctx, depth, iter_best_score, ctx->seldepth, ctx->nodes,
                  result->time_ms, iter_pv, iter_pv_len);

        if (iter_best_score >= MATE - MAX_PLY) {
            break; /* mate found: no need to search deeper */
        }
        if (ctx->limits.soft_time_ms >= 0) {
            int64_t elapsed = now_ms() - ctx->start_ms;
            if (elapsed >= ctx->limits.soft_time_ms) {
                break;
            }
        }
    }

    result->seldepth = ctx->seldepth;
    result->nodes = ctx->nodes;
    result->time_ms = now_ms() - ctx->start_ms;
    free(ctx);
}
