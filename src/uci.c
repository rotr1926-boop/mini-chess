#define _POSIX_C_SOURCE 200809L

/*
 * UCI front end.
 *
 * Threading design: the main thread owns stdin, the game Position and all
 * position/option mutations.  A search runs in a separate pthread on a private
 * copy of the position.  The main thread keeps reading commands while the
 * worker searches, so "isready" is answered immediately, "stop" raises an
 * atomic flag (the worker then prints its bestmove and exits), and "quit"
 * stops, joins and exits cleanly.  Exactly one "bestmove" is printed by the
 * worker at the end of every started search.  All output lines are serialized
 * through g_out_lock.
 */
#include "uci.h"
#include "attacks.h"
#include "board.h"
#include "eval.h"
#include "movegen.h"
#include "search.h"
#include "tt.h"
#include "zobrist.h"

#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    Position pos;
    SearchLimits limits;
    SearchResult result;
} SearchJob;

static Position *g_game = NULL;
static pthread_mutex_t g_out_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_thread;
static bool g_thread_live = false;
static atomic_bool g_stop = false;
static SearchJob *g_job = NULL;

static void out_line(const char *line) {
    pthread_mutex_lock(&g_out_lock);
    fputs(line, stdout);
    fflush(stdout);
    pthread_mutex_unlock(&g_out_lock);
}

static void uci_printf(const char *fmt, ...) {
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    out_line(buf);
}

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool str_ieq(const char *a, const char *b) {
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool parse_ll(const char *s, long long *out) {
    if (!s || !*s) {
        return false;
    }
    errno = 0;
    char *end = NULL;
    long long v = strtoll(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0') {
        return false;
    }
    *out = v;
    return true;
}

static void search_output_cb(const char *line) {
    out_line(line);
}

/* Stops and joins any live search worker.  A worker that has not finished
 * yet sees the atomic stop flag, prints its bestmove and returns promptly. */
static void stop_and_join(void) {
    if (!g_thread_live) {
        return;
    }
    atomic_store_explicit(&g_stop, true, memory_order_relaxed);
    pthread_join(g_thread, NULL);
    free(g_job);
    g_job = NULL;
    g_thread_live = false;
}

static void *search_worker(void *arg) {
    SearchJob *job = (SearchJob *)arg;
    search_start(&job->pos, &job->limits, &job->result);
    char best[8];
    if (job->result.best_move == MOVE_NONE) {
        strcpy(best, "0000");
    } else {
        move_to_uci(job->result.best_move, best);
    }
    uci_printf("bestmove %s\n", best);
    return NULL;
}

static bool start_search(const SearchLimits *limits) {
    stop_and_join();
    SearchJob *job = malloc(sizeof(SearchJob));
    if (!job) {
        uci_printf("info string out of memory\n");
        return false;
    }
    job->pos = *g_game;
    job->limits = *limits;
    memset(&job->result, 0, sizeof(job->result));
    atomic_store_explicit(&g_stop, false, memory_order_relaxed);
    g_job = job;
    if (pthread_create(&g_thread, NULL, search_worker, job) != 0) {
        free(job);
        g_job = NULL;
        uci_printf("info string failed to start search thread\n");
        return false;
    }
    g_thread_live = true;
    return true;
}

static void append_word(char *dst, size_t cap, const char *word) {
    size_t len = strlen(dst);
    if (len > 0 && len + 1 < cap) {
        dst[len++] = ' ';
        dst[len] = '\0';
    }
    if (len + strlen(word) + 1 <= cap) {
        memcpy(dst + len, word, strlen(word) + 1);
    }
}

static void cmd_uci(void) {
    out_line("id name mini-chess 1.0\n"
             "id author rotr1926-boop\n"
             "option name Hash type spin default 64 min 1 max 4096\n"
             "option name Clear Hash type button\n"
             "uciok\n");
}

static void cmd_setoption(char **tok, int ntok) {
    char name[128] = "";
    char value[256] = "";
    int i = 1;
    if (i < ntok && str_ieq(tok[i], "name")) {
        i++;
    }
    while (i < ntok && !str_ieq(tok[i], "value")) {
        append_word(name, sizeof(name), tok[i]);
        i++;
    }
    if (i < ntok && str_ieq(tok[i], "value")) {
        i++;
        while (i < ntok) {
            append_word(value, sizeof(value), tok[i]);
            i++;
        }
    }

    if (str_ieq(name, "Hash")) {
        long long mb = 0;
        if (!parse_ll(value, &mb) || mb < 1 || mb > 4096) {
            uci_printf("info string invalid Hash value '%s' (expected 1..4096)\n", value);
            return;
        }
        stop_and_join();
        if (!tt_resize(&g_tt, (size_t)mb)) {
            uci_printf("info string failed to allocate %lld MB hash\n", mb);
        }
    } else if (str_ieq(name, "Clear Hash")) {
        stop_and_join();
        tt_clear(&g_tt);
    }
    /* Unknown options are ignored, as UCI permits. */
}

static void apply_move_tokens(Position *pos, char **tok, int ntok, int start) {
    for (int i = start; i < ntok; i++) {
        if (pos->ply >= MAX_HISTORY - MAX_PLY - 8) {
            uci_printf("info string too many moves for position history\n");
            break;
        }
        if (!apply_uci_move(pos, tok[i])) {
            uci_printf("info string illegal move '%s'\n", tok[i]);
            break;
        }
    }
}

static void cmd_position(char **tok, int ntok) {
    if (ntok < 2) {
        uci_printf("info string position command missing arguments\n");
        return;
    }
    stop_and_join();

    Position *tmp = malloc(sizeof(Position));
    if (!tmp) {
        uci_printf("info string out of memory\n");
        return;
    }

    if (str_ieq(tok[1], "startpos")) {
        if (!position_startpos(tmp)) {
            free(tmp);
            uci_printf("info string internal error: startpos FEN rejected\n");
            return;
        }
        if (ntok > 2) {
            if (str_ieq(tok[2], "moves")) {
                apply_move_tokens(tmp, tok, ntok, 3);
            } else {
                uci_printf("info string unexpected token '%s' after startpos\n", tok[2]);
            }
        }
        *g_game = *tmp;
        free(tmp);
        return;
    }

    if (str_ieq(tok[1], "fen")) {
        int moves_idx = ntok;
        for (int i = 2; i < ntok; i++) {
            if (str_ieq(tok[i], "moves")) {
                moves_idx = i;
                break;
            }
        }
        char fenbuf[512] = "";
        for (int i = 2; i < moves_idx; i++) {
            append_word(fenbuf, sizeof(fenbuf), tok[i]);
        }
        char err[160] = "";
        if (!fen_parse(fenbuf, tmp, err, sizeof(err))) {
            uci_printf("info string invalid FEN: %s\n", err[0] ? err : "parse error");
            free(tmp);
            return;
        }
        if (moves_idx < ntok) {
            apply_move_tokens(tmp, tok, ntok, moves_idx + 1);
        }
        *g_game = *tmp;
        free(tmp);
        return;
    }

    uci_printf("info string position expects 'startpos' or 'fen'\n");
    free(tmp);
}

static void cmd_display(void) {
    static const char *pieces = "PNBRQKpnbrqk";
    char buf[2048];
    int len = 0;
    char fen[128];
    fen_generate(g_game, fen, sizeof(fen));
    len += snprintf(buf + len, sizeof(buf) - (size_t)len, "  +-----------------+\n");
    for (int r = 7; r >= 0; r--) {
        len += snprintf(buf + len, sizeof(buf) - (size_t)len, "%c |", '1' + r);
        for (int f = 0; f < 8; f++) {
            int p = g_game->board[r * 8 + f];
            char c = (p == EMPTY) ? '.' : pieces[p];
            len += snprintf(buf + len, sizeof(buf) - (size_t)len, " %c", c);
        }
        len += snprintf(buf + len, sizeof(buf) - (size_t)len, " |\n  +-----------------+\n");
    }
    snprintf(buf + len, sizeof(buf) - (size_t)len,
             "    a b c d e f g h\nFEN: %s\nKey: %016llx\n",
             fen, (unsigned long long)g_game->key);
    out_line(buf);
}

static void cmd_perft(char **tok, int ntok) {
    long long depth = 0;
    if (ntok < 2 || !parse_ll(tok[1], &depth) || depth < 0 || depth > 10) {
        uci_printf("info string usage: perft <depth 0..10>\n");
        return;
    }
    stop_and_join();
    Position *tmp = malloc(sizeof(Position));
    if (!tmp) {
        uci_printf("info string out of memory\n");
        return;
    }
    *tmp = *g_game;
    int64_t start = now_ms();
    uint64_t nodes = perft(tmp, (int)depth);
    int64_t elapsed = now_ms() - start;
    if (elapsed < 0) {
        elapsed = 0;
    }
    uint64_t denom = elapsed > 0 ? (uint64_t)elapsed : 1;
    uint64_t nps = nodes * 1000ULL / denom;
    uci_printf("perft depth %d nodes %llu time %lld ms nps %llu\n",
               (int)depth, (unsigned long long)nodes, (long long)elapsed,
               (unsigned long long)nps);
    free(tmp);
}

static bool take_number(char **tok, int ntok, int *i, long long *out) {
    if (*i >= ntok) {
        return false;
    }
    bool ok = parse_ll(tok[*i], out);
    (*i)++;
    return ok;
}

static void cmd_go(char **tok, int ntok) {
    SearchLimits lim;
    memset(&lim, 0, sizeof(lim));
    lim.max_depth = 6;
    lim.nodes_limit = 0;
    lim.soft_time_ms = -1;
    lim.hard_time_ms = -1;
    lim.infinite = false;
    lim.stop = &g_stop;
    lim.silent = false;

    bool depth_set = false, movetime_set = false;
    bool has_wtime = false, has_btime = false;
    bool has_winc = false, has_binc = false, has_mtg = false;
    long long wtime = 0, btime = 0, winc = 0, binc = 0, movetime = 0, mtg = 0;
    long long depth_val = 0;
    bool nodes_set = false;
    long long nodes_val = 0;
    const long long TIME_CLAMP = 1000000000000LL; /* 1e12 ms */
    const long long NODE_CLAMP = 1000000000000000LL; /* 1e15 */

    int i = 1;
    while (i < ntok) {
        const char *t = tok[i++];
        long long v = 0;
        if (str_ieq(t, "infinite")) {
            lim.infinite = true;
        } else if (str_ieq(t, "ponder")) {
            /* Pondering is not implemented; treat as a normal search with
             * whatever other limits were supplied. */
        } else if (str_ieq(t, "wtime")) {
            if (take_number(tok, ntok, &i, &v) && v >= 0) {
                wtime = v > TIME_CLAMP ? TIME_CLAMP : v;
                has_wtime = true;
            }
        } else if (str_ieq(t, "btime")) {
            if (take_number(tok, ntok, &i, &v) && v >= 0) {
                btime = v > TIME_CLAMP ? TIME_CLAMP : v;
                has_btime = true;
            }
        } else if (str_ieq(t, "winc")) {
            if (take_number(tok, ntok, &i, &v) && v >= 0) {
                winc = v > TIME_CLAMP ? TIME_CLAMP : v;
                has_winc = true;
            }
        } else if (str_ieq(t, "binc")) {
            if (take_number(tok, ntok, &i, &v) && v >= 0) {
                binc = v > TIME_CLAMP ? TIME_CLAMP : v;
                has_binc = true;
            }
        } else if (str_ieq(t, "movestogo")) {
            if (take_number(tok, ntok, &i, &v) && v > 0) {
                mtg = v > 1000000 ? 1000000 : v;
                has_mtg = true;
            }
        } else if (str_ieq(t, "movetime")) {
            if (take_number(tok, ntok, &i, &v) && v > 0) {
                movetime = v > TIME_CLAMP ? TIME_CLAMP : v;
                movetime_set = true;
            }
        } else if (str_ieq(t, "depth")) {
            if (take_number(tok, ntok, &i, &v) && v > 0) {
                if (v > MAX_SEARCH_DEPTH) {
                    v = MAX_SEARCH_DEPTH;
                }
                depth_val = v;
                depth_set = true;
            }
        } else if (str_ieq(t, "nodes")) {
            if (take_number(tok, ntok, &i, &v) && v > 0) {
                nodes_val = v > NODE_CLAMP ? NODE_CLAMP : v;
                nodes_set = true;
            }
        } else if (str_ieq(t, "mate")) {
            long long ignored = 0;
            take_number(tok, ntok, &i, &ignored); /* unsupported, ignored */
        }
        /* Unknown tokens are tolerated and ignored. */
    }

    if (lim.infinite) {
        lim.max_depth = depth_set ? (int)depth_val : MAX_SEARCH_DEPTH;
        lim.soft_time_ms = -1;
        lim.hard_time_ms = -1;
    } else {
        bool side_white = (g_game->side == WHITE);
        bool has_clock = side_white ? has_wtime : has_btime;
        if (movetime_set) {
            long long hard = movetime - movetime / 10;
            if (hard < 1) {
                hard = 1;
            }
            lim.soft_time_ms = hard;
            lim.hard_time_ms = hard;
        } else if (has_clock) {
            long long tl = side_white ? wtime : btime;
            long long inc = 0;
            if (side_white && has_winc) inc = winc;
            if (!side_white && has_binc) inc = binc;
            long long alloc;
            if (has_mtg && mtg > 1) {
                alloc = tl / mtg + inc * 3 / 4;
            } else {
                alloc = tl / 30 + inc * 3 / 4;
            }
            if (alloc < 1) {
                alloc = 1;
            }
            long long margin = tl / 10;
            if (margin < 30) {
                margin = 30;
            }
            long long cap = tl - margin;
            if (cap < tl / 2) {
                cap = tl / 2;
            }
            if (cap < 1) {
                cap = 1;
            }
            long long hard = alloc * 3;
            if (hard > cap) {
                hard = cap;
            }
            long long soft = alloc;
            if (soft > hard) {
                soft = hard;
            }
            if (soft < 1) soft = 1;
            if (hard < 1) hard = 1;
            lim.soft_time_ms = soft;
            lim.hard_time_ms = hard;
        }
        if (nodes_set) {
            lim.nodes_limit = (uint64_t)nodes_val;
        }
        if (depth_set) {
            lim.max_depth = (int)depth_val;
        } else if (movetime_set || has_clock || nodes_set) {
            lim.max_depth = MAX_SEARCH_DEPTH;
        } else {
            lim.max_depth = 6; /* bare "go" falls back to a fixed depth */
        }
    }

    start_search(&lim);
}

int uci_loop(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    init_attacks();
    init_zobrist();
    init_eval();
    tt_init(&g_tt);
    if (!tt_resize(&g_tt, 64)) {
        fprintf(stderr, "mini-chess: failed to allocate default hash\n");
        return 1;
    }
    search_set_output(search_output_cb);

    g_game = malloc(sizeof(Position));
    if (!g_game) {
        fprintf(stderr, "mini-chess: out of memory\n");
        tt_free(&g_tt);
        return 1;
    }
    if (!position_startpos(g_game)) {
        fprintf(stderr, "mini-chess: internal startpos error\n");
        free(g_game);
        tt_free(&g_tt);
        return 1;
    }

    char *line = NULL;
    size_t cap = 0;
    ssize_t nread;
    while ((nread = getline(&line, &cap, stdin)) >= 0) {
        (void)nread;
        char *tok[256];
        int ntok = 0;
        char *save = NULL;
        char *t = strtok_r(line, " \t\r\n", &save);
        while (t && ntok < 256) {
            tok[ntok++] = t;
            t = strtok_r(NULL, " \t\r\n", &save);
        }
        if (ntok == 0) {
            continue;
        }
        if (str_ieq(tok[0], "uci")) {
            cmd_uci();
        } else if (str_ieq(tok[0], "isready")) {
            uci_printf("readyok\n");
        } else if (str_ieq(tok[0], "setoption")) {
            cmd_setoption(tok, ntok);
        } else if (str_ieq(tok[0], "ucinewgame")) {
            stop_and_join();
            if (!position_startpos(g_game)) {
                uci_printf("info string internal error resetting game\n");
            }
            tt_clear(&g_tt);
        } else if (str_ieq(tok[0], "position")) {
            cmd_position(tok, ntok);
        } else if (str_ieq(tok[0], "go")) {
            cmd_go(tok, ntok);
        } else if (str_ieq(tok[0], "stop")) {
            stop_and_join();
        } else if (str_ieq(tok[0], "d")) {
            cmd_display();
        } else if (str_ieq(tok[0], "perft")) {
            cmd_perft(tok, ntok);
        } else if (str_ieq(tok[0], "quit")) {
            stop_and_join();
            break;
        }
        /* Unknown commands and blank lines are ignored. */
    }

    stop_and_join();
    free(line);
    free(g_game);
    g_game = NULL;
    tt_free(&g_tt);
    return 0;
}
