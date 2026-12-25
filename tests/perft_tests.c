#define _POSIX_C_SOURCE 200809L

/*
 * Perft correctness suite.
 *
 * Usage:
 *   build/perft_tests            full standard suite (required positions)
 *   build/perft_tests --quick    small subset (used by ThreadSanitizer target)
 *   build/perft_tests --deep     standard suite plus deeper known values
 *   build/perft_tests --san      standard suite (sanitizer build)
 */
#include "attacks.h"
#include "board.h"
#include "movegen.h"
#include "zobrist.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define START_FEN "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"
#define KIWI_FEN "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1"
#define POS3_FEN "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1"
#define POS4_FEN "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1"
#define POS5_FEN "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8"
#define POS6_FEN "r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10"

typedef struct {
    const char *name;
    const char *fen;
    int depth;
    uint64_t expected;
} PerftCase;

static const PerftCase quick_cases[] = {
    {"startpos", START_FEN, 1, 20},
    {"startpos", START_FEN, 2, 400},
    {"startpos", START_FEN, 3, 8902},
    {"kiwipete", KIWI_FEN, 1, 48},
    {"kiwipete", KIWI_FEN, 2, 2039},
    {"kiwipete", KIWI_FEN, 3, 97862},
    {"pos3", POS3_FEN, 1, 14},
    {"pos3", POS3_FEN, 2, 191},
    {"pos3", POS3_FEN, 3, 2812},
    {"pos4", POS4_FEN, 1, 6},
    {"pos4", POS4_FEN, 2, 264},
    {"pos5", POS5_FEN, 1, 44},
    {"pos5", POS5_FEN, 2, 1486},
    {"pos6", POS6_FEN, 1, 46},
    {"pos6", POS6_FEN, 2, 2079},
    {"illegal_ep", "3k4/3p4/8/K1P4r/8/8/8/8 b - - 0 1", 2, 92},
    {"castling_both", "r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1", 2, 568},
    {"promotion", "4k3/P7/8/8/8/8/8/4K3 w - - 0 1", 2, 41},
    {"en_passant", "4k3/8/8/3pP3/8/8/8/4K3 w - d6 0 1", 2, 38},
    {"castle_transit_attack", "4k3/8/8/8/8/8/6q1/R3K2R w KQ - 0 1", 2, 528},
};

static const PerftCase standard_cases[] = {
    {"startpos", START_FEN, 1, 20},
    {"startpos", START_FEN, 2, 400},
    {"startpos", START_FEN, 3, 8902},
    {"startpos", START_FEN, 4, 197281},
    {"startpos", START_FEN, 5, 4865609},

    {"kiwipete", KIWI_FEN, 1, 48},
    {"kiwipete", KIWI_FEN, 2, 2039},
    {"kiwipete", KIWI_FEN, 3, 97862},
    {"kiwipete", KIWI_FEN, 4, 4085603},

    {"pos3", POS3_FEN, 1, 14},
    {"pos3", POS3_FEN, 2, 191},
    {"pos3", POS3_FEN, 3, 2812},
    {"pos3", POS3_FEN, 4, 43238},
    {"pos3", POS3_FEN, 5, 674624},

    {"pos4", POS4_FEN, 1, 6},
    {"pos4", POS4_FEN, 2, 264},
    {"pos4", POS4_FEN, 3, 9467},
    {"pos4", POS4_FEN, 4, 422333},

    {"pos5", POS5_FEN, 1, 44},
    {"pos5", POS5_FEN, 2, 1486},
    {"pos5", POS5_FEN, 3, 62379},
    {"pos5", POS5_FEN, 4, 2103487},

    {"pos6", POS6_FEN, 1, 46},
    {"pos6", POS6_FEN, 2, 2079},
    {"pos6", POS6_FEN, 3, 89890},
    {"pos6", POS6_FEN, 4, 3894594},

    /* Extra edge positions; expected values were cross-checked at depth 3
     * against the independent Python rules implementation in tests/chess_ref.py
     * (and depth 1/2 sanity values are obvious by hand). */
    {"illegal_ep_rank_pin", "3k4/3p4/8/K1P4r/8/8/8/8 b - - 0 1", 3, 1670},
    {"castling_both_sides", "r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1", 3, 13744},
    {"promotion_choices", "4k3/P7/8/8/8/8/8/4K3 w - - 0 1", 3, 500},
    {"en_passant_now", "4k3/8/8/3pP3/8/8/8/4K3 w - d6 0 1", 3, 276},
    {"castle_transit_attacked", "4k3/8/8/8/8/8/6q1/R3K2R w KQ - 0 1", 3, 9513},
};

static const PerftCase deep_cases[] = {
    {"startpos", START_FEN, 6, 119060324ULL},
    {"kiwipete", KIWI_FEN, 5, 193690690ULL},
    {"pos3", POS3_FEN, 6, 11030083ULL},
    {"pos4", POS4_FEN, 5, 15833292ULL},
    {"pos5", POS5_FEN, 5, 89941194ULL},
    {"pos6", POS6_FEN, 5, 164075551ULL},
};

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool run_suite(const char *label, const PerftCase *cases, size_t count) {
    int passed = 0;
    int failed = 0;
    uint64_t total_nodes = 0;
    int64_t total_ms = 0;
    printf("== perft suite: %s (%zu cases) ==\n", label, count);
    for (size_t i = 0; i < count; i++) {
        const PerftCase *c = &cases[i];
        Position pos;
        char err[160] = "";
        if (!fen_parse(c->fen, &pos, err, sizeof(err))) {
            printf("FAIL %-24s d%-2d bad FEN: %s\n", c->name, c->depth, err);
            failed++;
            continue;
        }
        char before_fen[128];
        fen_generate(&pos, before_fen, sizeof(before_fen));
        uint64_t before_key = pos.key;
        int64_t t0 = now_ms();
        uint64_t got = perft(&pos, c->depth);
        int64_t elapsed = now_ms() - t0;
        char after_fen[128];
        fen_generate(&pos, after_fen, sizeof(after_fen));
        bool restored = (pos.ply == 0) && (pos.key == before_key) &&
                        (strcmp(before_fen, after_fen) == 0);
        bool ok = (got == c->expected) && restored;
        printf("%s %-24s d%-2d nodes %-11llu expected %-11llu %6lld ms\n",
               ok ? "PASS" : "FAIL", c->name, c->depth,
               (unsigned long long)got, (unsigned long long)c->expected,
               (long long)elapsed);
        if (ok) {
            passed++;
        } else {
            failed++;
            if (!restored) {
                printf("     position not restored after perft!\n");
            }
        }
        total_nodes += got;
        total_ms += elapsed;
    }
    uint64_t nps = total_ms > 0 ? total_nodes * 1000ULL / (uint64_t)total_ms
                                : total_nodes * 1000ULL;
    printf("== %s: %d passed, %d failed, nodes %llu, time %lld ms, nps %llu ==\n",
           label, passed, failed, (unsigned long long)total_nodes,
           (long long)total_ms, (unsigned long long)nps);
    return failed == 0;
}

int main(int argc, char **argv) {
    init_attacks();
    init_zobrist();
    bool ok = true;
    if (argc > 1 && strcmp(argv[1], "--quick") == 0) {
        ok = run_suite("quick", quick_cases,
                       sizeof(quick_cases) / sizeof(quick_cases[0]));
    } else if (argc > 1 && strcmp(argv[1], "--deep") == 0) {
        ok = run_suite("standard", standard_cases,
                       sizeof(standard_cases) / sizeof(standard_cases[0]));
        if (ok) {
            ok = run_suite("deep", deep_cases,
                           sizeof(deep_cases) / sizeof(deep_cases[0]));
        }
    } else {
        /* default and --san run the full standard suite */
        ok = run_suite("standard", standard_cases,
                       sizeof(standard_cases) / sizeof(standard_cases[0]));
    }
    return ok ? 0 : 1;
}
