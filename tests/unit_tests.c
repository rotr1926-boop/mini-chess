#define _POSIX_C_SOURCE 200809L

/*
 * Self-contained C unit tests for mini-chess.
 *
 * Covers attack tables, FEN validation/I/O, make/unmake symmetry over random
 * games, Zobrist incremental vs recomputation, legal-move edge cases,
 * repetition/50-move/insufficient-material rules, the transposition table,
 * evaluation sanity, and search behavior (mates, tactics, draw scores,
 * limits, legality on random positions).
 */
#include "attacks.h"
#include "board.h"
#include "eval.h"
#include "movegen.h"
#include "search.h"
#include "tt.h"
#include "zobrist.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static uint64_t g_rng = 0x123456789ABCDEF0ULL;

static uint64_t rng64(void) {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return g_rng;
}

static int rng_below(int n) {
    return (int)(rng64() % (uint64_t)n);
}

static bool parse_ok(const char *fen, Position *pos) {
    char err[160] = "";
    bool ok = fen_parse(fen, pos, err, sizeof(err));
    if (!ok) {
        printf("FAIL unexpected FEN rejection: %s (%s)\n", fen, err);
        g_failures++;
        g_checks++;
    }
    return ok;
}

static bool list_contains(const MoveList *list, Move m) {
    for (int i = 0; i < list->count; i++) {
        if (list->moves[i] == m) {
            return true;
        }
    }
    return false;
}

static bool legal_list_has(Position *pos, const char *uci) {
    Move m = parse_uci_move(pos, uci);
    return m != MOVE_NONE;
}

static bool position_consistent(const Position *pos) {
    uint64_t bb[12] = {0};
    uint64_t color[2] = {0};
    uint64_t occ = 0;
    for (int sq = 0; sq < 64; sq++) {
        int p = pos->board[sq];
        if (p == EMPTY) {
            continue;
        }
        if (p < 0 || p >= 12) {
            return false;
        }
        bb[p] |= bit(sq);
        color[piece_color(p)] |= bit(sq);
        occ |= bit(sq);
    }
    for (int p = 0; p < 12; p++) {
        if (pos->bb[p] != bb[p]) return false;
    }
    if (pos->color_bb[0] != color[0] || pos->color_bb[1] != color[1]) return false;
    if (pos->occupied != occ) return false;
    if (pos->board[pos->king_sq[WHITE]] != WK) return false;
    if (pos->board[pos->king_sq[BLACK]] != BK) return false;
    if (pos->key != compute_key(pos)) return false;
    if (pos->ply < 0 || pos->ply >= MAX_HISTORY) return false;
    if (pos->history[pos->ply] != pos->key) return false;
    return true;
}

typedef struct {
    uint8_t board[64];
    uint64_t bb[12];
    uint64_t color_bb[2];
    uint64_t occupied;
    uint8_t side;
    uint8_t castling;
    int8_t ep;
    uint8_t king_sq[2];
    int halfmove;
    int fullmove;
    uint64_t key;
    int ply;
    uint64_t history[300];
} Snapshot;

static void snap_capture(const Position *pos, Snapshot *s) {
    memcpy(s->board, pos->board, sizeof(s->board));
    memcpy(s->bb, pos->bb, sizeof(s->bb));
    memcpy(s->color_bb, pos->color_bb, sizeof(s->color_bb));
    s->occupied = pos->occupied;
    s->side = pos->side;
    s->castling = pos->castling;
    s->ep = pos->ep;
    memcpy(s->king_sq, pos->king_sq, sizeof(s->king_sq));
    s->halfmove = pos->halfmove;
    s->fullmove = pos->fullmove;
    s->key = pos->key;
    s->ply = pos->ply;
    int n = pos->ply + 1;
    if (n > 300) n = 300;
    memcpy(s->history, pos->history, (size_t)n * sizeof(uint64_t));
}

static bool snap_equal(const Position *pos, const Snapshot *s) {
    if (memcmp(pos->board, s->board, sizeof(s->board)) != 0) return false;
    if (memcmp(pos->bb, s->bb, sizeof(s->bb)) != 0) return false;
    if (memcmp(pos->color_bb, s->color_bb, sizeof(s->color_bb)) != 0) return false;
    if (pos->occupied != s->occupied) return false;
    if (pos->side != s->side || pos->castling != s->castling ||
        pos->ep != s->ep) return false;
    if (memcmp(pos->king_sq, s->king_sq, sizeof(s->king_sq)) != 0) return false;
    if (pos->halfmove != s->halfmove || pos->fullmove != s->fullmove) return false;
    if (pos->key != s->key || pos->ply != s->ply) return false;
    int n = pos->ply + 1;
    if (n > 300) n = 300;
    return memcmp(pos->history, s->history, (size_t)n * sizeof(uint64_t)) == 0;
}

/* ------------------------------------------------------------------ */
/* Attacks and Zobrist                                                 */
/* ------------------------------------------------------------------ */

static void test_attacks_and_zobrist(void) {
    CHECK(attacks_selftest());
    CHECK(popcount64(knight_attacks[0]) == 2); /* a1 -> b3, c2 */
    CHECK(knight_attacks[0] == (bit(17) | bit(10)));
    CHECK(popcount64(king_attacks[0]) == 3);
    CHECK(king_attacks[0] == (bit(1) | bit(8) | bit(9)));
    CHECK(pawn_attacks[WHITE][8] == bit(17)); /* a2 -> b3 */
    CHECK(pawn_attacks[WHITE][9] == (bit(16) | bit(18))); /* b2 -> a3, c3 */
    CHECK(pawn_attacks[BLACK][49] == (bit(40) | bit(42))); /* b7 -> a6, c6 */

    /* UCI promotion letters must map to and from the right piece types. */
    {
        static const char *promo_ucis[4] = {"n", "b", "r", "q"};
        static const int promo_types[4] = {KNIGHT, BISHOP, ROOK, QUEEN};
        for (int i = 0; i < 4; i++) {
            Move pm = make_move_encoded(make_square(0, 6), make_square(0, 7),
                                        3 + promo_types[i]);
            char out[8];
            move_to_uci(pm, out);
            char want[8] = "a7a8?";
            want[4] = promo_ucis[i][0];
            CHECK_EQ_STR(out, want);
        }
    }

    Position pos;
    CHECK(parse_ok("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1", &pos));
    CHECK(position_consistent(&pos));
    /* Deterministic fixed key for startpos (splitmix64-seeded Zobrist). */
    CHECK(pos.key == 0x29bae6cd81640cefULL);
    CHECK(compute_key(&pos) == pos.key);

    uint64_t start_key = pos.key;
    /* Side to move is part of the key. */
    pos.side ^= 1;
    CHECK(compute_key(&pos) == (start_key ^ zob_side));
    pos.side ^= 1;

    /* Castling rights and ep square are part of the key. */
    pos.castling &= ~CASTLE_WK;
    CHECK(compute_key(&pos) != start_key);
    pos.castling |= CASTLE_WK;
    pos.ep = make_square(4, 2);
    CHECK(compute_key(&pos) != start_key);
    pos.ep = NO_SQUARE;
    CHECK(compute_key(&pos) == start_key);

    /* Incremental key matches recomputation through a normal move. */
    Move m = parse_uci_move(&pos, "e2e4");
    CHECK(m != MOVE_NONE);
    make_move(&pos, m);
    CHECK(pos.key == compute_key(&pos));
    CHECK(pos.ep == make_square(4, 2));
    unmake_move(&pos, m);
    CHECK(pos.key == compute_key(&pos));
    CHECK(pos.key == start_key);
    CHECK(position_consistent(&pos));
}

/* ------------------------------------------------------------------ */
/* FEN parsing / generation                                            */
/* ------------------------------------------------------------------ */

static void check_invalid_fen(const char *fen, const char *must_contain) {
    Position pos;
    char err[160] = "";
    bool ok = fen_parse(fen, &pos, err, sizeof(err));
    g_checks++;
    if (ok) {
        g_failures++;
        printf("FAIL invalid FEN accepted: \"%s\"\n", fen);
        return;
    }
    if (err[0] == '\0') {
        g_failures++;
        g_checks++;
        printf("FAIL no error message for invalid FEN: \"%s\"\n", fen);
        return;
    }
    if (must_contain && strstr(err, must_contain) == NULL) {
        g_failures++;
        g_checks++;
        printf("FAIL error \"%s\" for \"%s\" lacks substring \"%s\"\n", err, fen,
               must_contain);
    }
}

static void test_fen(void) {
    const char *valid[] = {
        "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
        "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1",
        "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1",
        "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1",
        "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8",
        "r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10",
        "3k4/3p4/8/K1P4r/8/8/8/8 b - - 0 1",
        "r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1",
        "4k3/P7/8/8/8/8/8/4K3 w - - 0 1",
        "4k3/8/8/3pP3/8/8/8/4K3 w - d6 0 1",
        "rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 1",
        "4k3/8/8/8/8/8/8/4K3 w - - 0 1", /* K vs K is legal to parse */
        "8/8/8/8/8/8/8/4K2k w - - 0 1",
        "4k3/8/8/8/8/8/8/R3K3 w Q - 12 42",
    };
    size_t nvalid = sizeof(valid) / sizeof(valid[0]);
    for (size_t i = 0; i < nvalid; i++) {
        Position pos;
        char err[160] = "";
        bool ok = fen_parse(valid[i], &pos, err, sizeof(err));
        CHECK(ok);
        if (!ok) {
            printf("  FEN: %s -> %s\n", valid[i], err);
            continue;
        }
        CHECK(position_consistent(&pos));
        char out[160];
        fen_generate(&pos, out, sizeof(out));
        Position pos2;
        CHECK(fen_parse(out, &pos2, err, sizeof(err)));
        CHECK(pos2.key == pos.key);
        CHECK(pos2.side == pos.side);
        CHECK(pos2.castling == pos.castling);
        CHECK(pos2.ep == pos.ep);
        CHECK(pos2.halfmove == pos.halfmove);
        CHECK(pos2.fullmove == pos.fullmove);
        char out2[160];
        fen_generate(&pos2, out2, sizeof(out2));
        CHECK_EQ_STR(out, out2);
    }

    /* Lenient 4/5-field FENs get default clocks, then regenerate in full. */
    Position pos;
    CHECK(parse_ok("4k3/8/8/8/8/8/8/4K3 w - -", &pos));
    CHECK_EQ_INT(pos.halfmove, 0);
    CHECK_EQ_INT(pos.fullmove, 1);
    CHECK(parse_ok("4k3/8/8/8/8/8/8/4K3 b - - 7", &pos));
    CHECK_EQ_INT(pos.halfmove, 7);
    CHECK_EQ_INT(pos.fullmove, 1);

    /* Startpos after 1.e4: ep square e3 is generated and round-trips. */
    CHECK(parse_ok("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1", &pos));
    CHECK(apply_uci_move(&pos, "e2e4"));
    char fen_after[160];
    fen_generate(&pos, fen_after, sizeof(fen_after));
    CHECK_EQ_STR(fen_after, "rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 1");

    /* Invalid FENs, each checking a clear error substring. */
    check_invalid_fen("", "fields");
    check_invalid_fen("4k3/8/8/8/8/8/8/4K3", "fields");
    check_invalid_fen("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR x KQkq - 0 1", "side");
    check_invalid_fen("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQx - 0 1", "castling");
    check_invalid_fen("4k3/8/8/8/8/8/8/4K3 w KQkq - 0 1", "castling");
    check_invalid_fen("r3k2r/8/8/8/8/8/8/R3K2R w KK - 0 1", "duplicate castling");
    check_invalid_fen("4k3/8/8/8/8/8/8/4K3 w - - 0 1 extra", "too many");
    check_invalid_fen("4k3/8/8/8/8/8/8/4K3 w - - 0 1x", "fullmove");
    check_invalid_fen("4k3/8/8/8/8/8/8/4K3 w - - 0 0", "fullmove");
    check_invalid_fen("4k3/8/8/8/8/8/8/4K3 w - - -1 1", "halfmove");
    check_invalid_fen("4k3/8/8/8/8/8/8/4K3 w - - abc 1", "halfmove");
    check_invalid_fen("4k3/8/8/8/8/8/8/4K3 w - e9 0 1", "en passant");
    check_invalid_fen("4k3/8/8/8/8/8/8/4K3 w - e4 0 1", "en passant");
    check_invalid_fen("4k3/8/8/8/4p3/8/8/4K3 w - e6 0 1", "en passant");
    check_invalid_fen("4k3/8/4N3/4p3/8/8/8/4K3 w - e6 0 1", "occupied");
    check_invalid_fen("4k3/8/8/8/8/8/8/8 w - - 0 1", "king");
    check_invalid_fen("4k3/8/8/8/8/8/8/3KK3 w - - 0 1", "king");
    check_invalid_fen("8/8/8/8/8/8/4k3/4K3 w - - 0 1", "adjacent");
    check_invalid_fen("4k3/8/8/8/8/8/8/4R1K1 w - - 0 1", "in check");
    check_invalid_fen("4k3/8/8/8/8/8/8/P3K3 w - - 0 1", "pawn");
    check_invalid_fen("4k3/pppppppp/p7/8/8/8/P7/4K3 w - - 0 1", "pawns");
    check_invalid_fen("4k3/8/8/8/8/8/PPPPPPPP/QQRBKN2 w - - 0 1", "promoted");
    check_invalid_fen("4k3/8/8/8/8/8/8/QQQQQQQQ w - - 0 1", "king");
    check_invalid_fen("4k3/8/8/8/8/N7/PPPPPPPP/QQRRBBNK w - - 0 1", "pieces");
    check_invalid_fen("4k3/8/8/8/8/8/8/4K3", "fields");
    check_invalid_fen("4k3/8/8/8/8/8/8/4K2X w - - 0 1", "character");
    check_invalid_fen("4k3/8/8/8/8/8/8/4K3/8 w - - 0 1", "ranks");
    check_invalid_fen("4k3/8/8/8/8/8/8/3K3 w - - 0 1", "files");
    check_invalid_fen("4k3/8/8/8/8/8/8/44 w - - 0 1", "consecutive");
}

/* ------------------------------------------------------------------ */
/* make/unmake targeted cases                                          */
/* ------------------------------------------------------------------ */

static void make_unmake_roundtrip(Position *pos, const char *uci, Move *out_move) {
    Move m = parse_uci_move(pos, uci);
    CHECK(m != MOVE_NONE);
    Snapshot before;
    snap_capture(pos, &before);
    uint64_t hist_before = pos->key;
    make_move(pos, m);
    CHECK(position_consistent(pos));
    CHECK(pos->ply == before.ply + 1);
    unmake_move(pos, m);
    CHECK(snap_equal(pos, &before));
    CHECK(pos->key == hist_before);
    CHECK(position_consistent(pos));
    if (out_move) *out_move = m;
}

static void test_make_unmake_targeted(void) {
    Position pos;
    Snapshot snap;

    /* White kingside and queenside castling: board, rook, king, rights. */
    const char *castle_fen = "r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1";
    CHECK(parse_ok(castle_fen, &pos));
    Move m = parse_uci_move(&pos, "e1g1");
    CHECK(m != MOVE_NONE);
    snap_capture(&pos, &snap);
    make_move(&pos, m);
    CHECK(pos.board[6] == WK && pos.board[5] == WR);
    CHECK(pos.board[4] == EMPTY && pos.board[7] == EMPTY);
    CHECK(pos.king_sq[WHITE] == 6);
    CHECK(pos.castling == (CASTLE_BK | CASTLE_BQ));
    CHECK(pos.halfmove == 1);
    CHECK(pos.key == compute_key(&pos));
    CHECK(position_consistent(&pos));
    unmake_move(&pos, m);
    CHECK(snap_equal(&pos, &snap));
    make_unmake_roundtrip(&pos, "e1c1", NULL);
    make_unmake_roundtrip(&pos, "e1g1", NULL);
    CHECK(parse_ok("r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1", &pos));
    m = parse_uci_move(&pos, "e1c1");
    make_move(&pos, m);
    CHECK(pos.board[2] == WK && pos.board[3] == WR);
    CHECK(pos.board[4] == EMPTY && pos.board[0] == EMPTY);
    CHECK(pos.castling == (CASTLE_BK | CASTLE_BQ));
    unmake_move(&pos, m);

    /* Black castling both sides and fullmove increment. */
    CHECK(parse_ok("r3k2r/8/8/8/8/8/8/R3K2R b KQkq - 0 1", &pos));
    m = parse_uci_move(&pos, "e8g8");
    CHECK(m != MOVE_NONE);
    snap_capture(&pos, &snap);
    make_move(&pos, m);
    CHECK(pos.board[62] == BK && pos.board[61] == BR);
    CHECK(pos.board[60] == EMPTY && pos.board[63] == EMPTY);
    CHECK(pos.castling == (CASTLE_WK | CASTLE_WQ));
    CHECK(pos.fullmove == 2);
    unmake_move(&pos, m);
    CHECK(snap_equal(&pos, &snap));
    make_unmake_roundtrip(&pos, "e8c8", NULL);

    /* Rights are dropped when a rook moves or is captured on its home square. */
    CHECK(parse_ok("r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1", &pos));
    m = parse_uci_move(&pos, "h1h5");
    CHECK(m != MOVE_NONE);
    make_move(&pos, m);
    CHECK(pos.castling == (CASTLE_WQ | CASTLE_BK | CASTLE_BQ));
    unmake_move(&pos, m);
    m = parse_uci_move(&pos, "e1e2");
    CHECK(m != MOVE_NONE);
    make_move(&pos, m);
    CHECK((pos.castling & (CASTLE_WK | CASTLE_WQ)) == 0);
    CHECK((pos.castling & (CASTLE_BK | CASTLE_BQ)) == (CASTLE_BK | CASTLE_BQ));
    unmake_move(&pos, m);

    CHECK(parse_ok("4k3/8/8/8/8/8/6b1/R3K2R b KQ - 0 1", &pos));
    m = parse_uci_move(&pos, "g2h1");
    CHECK(m != MOVE_NONE);
    make_move(&pos, m);
    CHECK(pos.castling == CASTLE_WQ);
    unmake_move(&pos, m);
    CHECK(parse_ok("4k3/8/8/8/8/8/1b6/R3K2R b KQ - 0 1", &pos));
    m = parse_uci_move(&pos, "b2a1");
    CHECK(m != MOVE_NONE);
    make_move(&pos, m);
    CHECK(pos.castling == CASTLE_WK);
    unmake_move(&pos, m);

    /* En passant capture removes the jumped pawn and resets the halfmove clock. */
    CHECK(parse_ok("4k3/8/8/3pP3/8/8/8/4K3 w - d6 0 1", &pos));
    m = parse_uci_move(&pos, "e5d6");
    CHECK(m != MOVE_NONE);
    CHECK(move_kind(m) == MK_EP);
    pos.halfmove = 17;
    snap_capture(&pos, &snap);
    make_move(&pos, m);
    CHECK(pos.board[43] == WP);  /* d6 */
    CHECK(pos.board[35] == EMPTY); /* d5 pawn gone */
    CHECK(pos.ep == NO_SQUARE);
    CHECK(pos.halfmove == 0);
    CHECK(pos.key == compute_key(&pos));
    unmake_move(&pos, m);
    CHECK(snap_equal(&pos, &snap));
    CHECK(pos.board[43] == EMPTY && pos.board[35] == BP);

    /* A double push sets the ep square only for one ply. */
    CHECK(parse_ok("4k3/8/8/8/8/8/4P3/4K3 w - - 0 1", &pos));
    m = parse_uci_move(&pos, "e2e4");
    CHECK(m != MOVE_NONE && move_kind(m) == MK_DOUBLE);
    make_move(&pos, m);
    CHECK(pos.ep == make_square(4, 2));
    CHECK(pos.halfmove == 0);
    Move reply = parse_uci_move(&pos, "e8e7");
    CHECK(reply != MOVE_NONE);
    make_move(&pos, reply);
    CHECK(pos.ep == NO_SQUARE);
    CHECK(pos.halfmove == 1);
    unmake_move(&pos, reply);
    CHECK(pos.ep == make_square(4, 2));
    unmake_move(&pos, m);
    CHECK(pos.ep == NO_SQUARE && pos.halfmove == 0);

    /* En-passant discovered check: c5xd6 would expose the king along rank 5. */
    CHECK(parse_ok("3k4/3p4/8/K1P4r/8/8/8/8 b - - 0 1", &pos));
    CHECK(apply_uci_move(&pos, "d7d5"));
    CHECK(pos.ep == make_square(3, 5)); /* d6 */
    MoveList pseudo;
    generate_moves(&pos, &pseudo);
    int ep_from = make_square(2, 4); /* c5 */
    int ep_to = make_square(3, 5);   /* d6 */
    Move ep_move = MOVE_NONE;
    for (int i = 0; i < pseudo.count; i++) {
        if (move_from(pseudo.moves[i]) == ep_from &&
            move_to(pseudo.moves[i]) == ep_to &&
            move_kind(pseudo.moves[i]) == MK_EP) {
            ep_move = pseudo.moves[i];
        }
    }
    CHECK(ep_move != MOVE_NONE); /* pseudo-legal generator offers it */
    Position tmp = pos;
    CHECK(!move_is_legal(&tmp, ep_move));
    CHECK(parse_uci_move(&pos, "c5d6") == MOVE_NONE);
    MoveList legal;
    generate_legal_moves(&pos, &legal);
    CHECK(!list_contains(&legal, ep_move));

    /* Pinned knight has pseudo moves but none are legal. */
    CHECK(parse_ok("4k3/4r3/8/8/8/8/4N3/4K3 w - - 0 1", &pos));
    MoveList pl;
    generate_moves(&pos, &pl);
    bool knight_pseudo = false;
    for (int i = 0; i < pl.count; i++) {
        if (move_from(pl.moves[i]) == make_square(4, 1)) knight_pseudo = true;
    }
    CHECK(knight_pseudo);
    generate_legal_moves(&pos, &pl);
    for (int i = 0; i < pl.count; i++) {
        CHECK(move_from(pl.moves[i]) != make_square(4, 1));
    }

    /* Castling through check, into check, and out of check. */
    CHECK(parse_ok("4k3/8/8/8/8/8/6q1/R3K2R w KQ - 0 1", &pos));
    CHECK(legal_list_has(&pos, "e1c1"));
    CHECK(!legal_list_has(&pos, "e1g1")); /* f1 and g1 attacked */
    CHECK(parse_ok("4k3/8/1b6/8/8/8/8/R3K2R w KQ - 0 1", &pos));
    CHECK(legal_list_has(&pos, "e1c1"));
    CHECK(!legal_list_has(&pos, "e1g1")); /* g1 attacked by bishop b6 */
    CHECK(parse_ok("4r1k1/8/8/8/8/8/8/R3K2R w KQ - 0 1", &pos));
    CHECK(in_check(&pos, WHITE));
    CHECK(!legal_list_has(&pos, "e1g1"));
    CHECK(!legal_list_has(&pos, "e1c1"));

    /* Promotion choices for a quiet push and a capture. */
    CHECK(parse_ok("4k3/P7/8/8/8/8/8/4K3 w - - 0 1", &pos));
    MoveList promos;
    generate_legal_moves(&pos, &promos);
    int promo_count = 0;
    for (int i = 0; i < promos.count; i++) {
        if (move_from(promos.moves[i]) == make_square(0, 6) &&
            move_to(promos.moves[i]) == make_square(0, 7) && move_is_promo(promos.moves[i])) {
            promo_count++;
        }
    }
    CHECK_EQ_INT(promo_count, 4);
    const char *promo_ucis[4] = {"a7a8n", "a7a8b", "a7a8r", "a7a8q"};
    int promo_types[4] = {KNIGHT, BISHOP, ROOK, QUEEN};
    for (int i = 0; i < 4; i++) {
        Position p2;
        CHECK(parse_ok("4k3/P7/8/8/8/8/8/4K3 w - - 0 1", &p2));
        Move pm = parse_uci_move(&p2, promo_ucis[i]);
        CHECK(pm != MOVE_NONE);
        make_move(&p2, pm);
        CHECK(p2.board[make_square(0, 7)] == make_piece(WHITE, promo_types[i]));
        CHECK(position_consistent(&p2));
        unmake_move(&p2, pm);
    }
    make_unmake_roundtrip(&pos, "a7a8q", NULL);

    CHECK(parse_ok("1n2k3/P7/8/8/8/8/8/4K3 w - - 0 1", &pos));
    generate_legal_moves(&pos, &promos);
    int cap_promo_count = 0;
    for (int i = 0; i < promos.count; i++) {
        if (move_from(promos.moves[i]) == make_square(0, 6) &&
            move_to(promos.moves[i]) == make_square(1, 7) && move_is_promo(promos.moves[i])) {
            cap_promo_count++;
        }
    }
    CHECK_EQ_INT(cap_promo_count, 4);
    for (int i = 0; i < 4; i++) {
        Position p2;
        CHECK(parse_ok("1n2k3/P7/8/8/8/8/8/4K3 w - - 0 1", &p2));
        char uci[8] = "a7b8?";
        uci[4] = promo_ucis[i][4];
        Move pm = parse_uci_move(&p2, uci);
        CHECK(pm != MOVE_NONE);
        make_move(&p2, pm);
        CHECK(p2.board[make_square(1, 7)] == make_piece(WHITE, promo_types[i]));
        CHECK(p2.board[make_square(0, 6)] == EMPTY);
        CHECK(position_consistent(&p2));
        unmake_move(&p2, pm);
    }

    /* Halfmove clock resets on a capture. */
    CHECK(parse_ok("4k3/8/8/8/8/8/4r3/4K2R w K - 37 20", &pos));
    CHECK(in_check(&pos, WHITE));
    m = parse_uci_move(&pos, "e1e2");
    CHECK(m != MOVE_NONE);
    snap_capture(&pos, &snap);
    make_move(&pos, m);
    CHECK(pos.halfmove == 0);
    CHECK(pos.board[make_square(4, 1)] == WK);
    unmake_move(&pos, m);
    CHECK(snap_equal(&pos, &snap));
}

/* ------------------------------------------------------------------ */
/* Random make/unmake and Zobrist symmetry                             */
/* ------------------------------------------------------------------ */

static void test_make_unmake_random(void) {
    const char *fens[] = {
        "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
        "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1",
        "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1",
        "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1",
        "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8",
        "r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10",
        "r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1",
        "4k3/8/8/3pP3/8/8/8/4K3 w - d6 0 1",
        "1n2k3/P7/8/8/8/8/8/4K3 w - - 0 1",
        "8/2P5/8/8/8/8/2k5/4K3 w - - 0 1",
    };
    const int nfens = (int)(sizeof(fens) / sizeof(fens[0]));
    int moves_checked = 0;
    int nulls_checked = 0;
    int castles_seen = 0;
    int eps_seen = 0;
    int promos_seen = 0;
    int games = 48;

    for (int game = 0; game < games; game++) {
        Position pos;
        if (!parse_ok(fens[game % nfens], &pos)) {
            continue;
        }
        for (int step = 0; step < 32; step++) {
            MoveList pseudo;
            generate_moves(&pos, &pseudo);
            Move legal[MAX_MOVES];
            int nlegal = 0;
            for (int i = 0; i < pseudo.count; i++) {
                Move m = pseudo.moves[i];
                Snapshot before;
                snap_capture(&pos, &before);
                make_move(&pos, m);
                if (!position_consistent(&pos)) {
                    CHECK(false);
                }
                bool ok = !is_square_attacked(&pos, pos.king_sq[before.side], pos.side);
                unmake_move(&pos, m);
                if (!snap_equal(&pos, &before)) {
                    CHECK(false);
                }
                moves_checked++;
                if (ok) {
                    legal[nlegal++] = m;
                }
            }
            if (nlegal == 0) {
                break;
            }
            Move chosen = legal[rng_below(nlegal)];
            if (move_kind(chosen) == MK_CASTLE) castles_seen++;
            if (move_kind(chosen) == MK_EP) eps_seen++;
            if (move_is_promo(chosen)) promos_seen++;
            make_move(&pos, chosen);
            CHECK(position_consistent(&pos));
            if ((step % 5) == 4) {
                Snapshot before_null;
                snap_capture(&pos, &before_null);
                make_null_move(&pos);
                CHECK(pos.key == compute_key(&pos));
                CHECK(pos.ep == NO_SQUARE);
                CHECK(!snap_equal(&pos, &before_null));
                unmake_null_move(&pos);
                CHECK(snap_equal(&pos, &before_null));
                nulls_checked++;
            }
        }
    }
    CHECK(moves_checked > 10000);
    CHECK(nulls_checked > 100);
    CHECK(castles_seen > 0);
    CHECK(eps_seen > 0);
    CHECK(promos_seen > 0);
}

/* ------------------------------------------------------------------ */
/* Repetition, fifty-move rule, insufficient material                  */
/* ------------------------------------------------------------------ */

static void test_rules(void) {
    Position pos;
    CHECK(parse_ok("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1", &pos));
    CHECK_EQ_INT(position_repetition_count(&pos), 1);
    CHECK(!position_is_repetition(&pos));
    CHECK(!position_is_threefold(&pos));

    CHECK(apply_uci_move(&pos, "g1f3"));
    CHECK(apply_uci_move(&pos, "g8f6"));
    CHECK(apply_uci_move(&pos, "f3g1"));
    CHECK(apply_uci_move(&pos, "f6g8"));
    CHECK_EQ_INT(position_repetition_count(&pos), 2);
    CHECK(position_is_repetition(&pos));
    CHECK(!position_is_threefold(&pos));
    CHECK(apply_uci_move(&pos, "g1f3"));
    CHECK(apply_uci_move(&pos, "g8f6"));
    CHECK(apply_uci_move(&pos, "f3g1"));
    CHECK(apply_uci_move(&pos, "f6g8"));
    CHECK_EQ_INT(position_repetition_count(&pos), 3);
    CHECK(position_is_threefold(&pos));
    CHECK(pos.key == compute_key(&pos));

    /* Castling rights and ep square are included in repetition identity. */
    Position p1, p2;
    CHECK(parse_ok("r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1", &p1));
    CHECK(parse_ok("r3k2r/8/8/8/8/8/8/R3K2R w Kkq - 0 1", &p2));
    CHECK(p1.key != p2.key);
    CHECK(parse_ok("4k3/8/8/8/4P3/8/8/4K3 b - e3 0 1", &p1));
    CHECK(parse_ok("4k3/8/8/8/4P3/8/8/4K3 b - - 0 1", &p2));
    CHECK(p1.key != p2.key);

    /* Fifty-move flag boundary and irreversible move reset. */
    CHECK(parse_ok("4k3/8/8/8/8/8/8/R3K3 w Q - 99 60", &pos));
    CHECK(apply_uci_move(&pos, "e1e2"));
    CHECK_EQ_INT(pos.halfmove, 100);
    CHECK(parse_ok("4k3/8/8/8/8/8/4r3/4K2R w K - 37 20", &pos));
    CHECK(apply_uci_move(&pos, "e1e2"));
    CHECK_EQ_INT(pos.halfmove, 0);
    CHECK(parse_ok("4k3/8/8/8/8/8/4P3/4K3 w - - 37 20", &pos));
    CHECK(apply_uci_move(&pos, "e2e4"));
    CHECK_EQ_INT(pos.halfmove, 0);

    /* Insufficient material cases. */
    CHECK(parse_ok("4k3/8/8/8/8/8/8/4K3 w - - 0 1", &pos));
    CHECK(is_insufficient_material(&pos));
    CHECK(parse_ok("4k3/8/8/8/8/8/8/2B1K3 w - - 0 1", &pos));
    CHECK(is_insufficient_material(&pos));
    CHECK(parse_ok("4k3/8/8/8/8/8/8/4K1N1 w - - 0 1", &pos));
    CHECK(is_insufficient_material(&pos));
    CHECK(parse_ok("4k3/8/8/8/8/8/8/2B1K1n1 w - - 0 1", &pos));
    CHECK(!is_insufficient_material(&pos));
    CHECK(parse_ok("4kb2/8/8/8/8/8/8/2B1K3 w - - 0 1", &pos));
    CHECK(is_insufficient_material(&pos)); /* bishops on same color squares */
    CHECK(parse_ok("4k1b1/8/8/8/8/8/8/2B1K3 w - - 0 1", &pos));
    CHECK(!is_insufficient_material(&pos)); /* opposite-colored bishops */
    CHECK(parse_ok("4k3/8/8/8/8/8/8/4KNN1 w - - 0 1", &pos));
    CHECK(!is_insufficient_material(&pos));
    CHECK(parse_ok("4k3/8/8/8/8/8/8/Q3K3 w - - 0 1", &pos));
    CHECK(!is_insufficient_material(&pos));

    /* Checkmate takes precedence over a fifty-move claim in the search. */
    SearchResult sr;
    SearchLimits lim;
    memset(&lim, 0, sizeof(lim));
    lim.max_depth = 3;
    lim.soft_time_ms = -1;
    lim.hard_time_ms = -1;
    lim.silent = true;
    CHECK(parse_ok("7k/6Q1/6K1/8/8/8/8/8 b - - 100 80", &pos));
    search_start(&pos, &lim, &sr);
    CHECK(sr.best_move == MOVE_NONE);
    CHECK_EQ_INT(sr.score, -MATE);
    CHECK(position_consistent(&pos));

    /* Stalemate, checkmate and empty move lists. */
    CHECK(parse_ok("7k/5Q2/6K1/8/8/8/8/8 b - - 0 1", &pos));
    CHECK(!in_check(&pos, BLACK));
    MoveList ml;
    generate_legal_moves(&pos, &ml);
    CHECK_EQ_INT(ml.count, 0);
    CHECK(parse_ok("7k/6Q1/6K1/8/8/8/8/8 b - - 0 1", &pos));
    CHECK(in_check(&pos, BLACK));
    generate_legal_moves(&pos, &ml);
    CHECK_EQ_INT(ml.count, 0);
}

/* ------------------------------------------------------------------ */
/* Transposition table                                                 */
/* ------------------------------------------------------------------ */

static void test_tt(void) {
    TT tt;
    tt_init(&tt);
    CHECK(!tt_probe(&tt, 123, 0, &(TTData){0}));

    /* Invalid resize is rejected and leaves the current table untouched. */
    CHECK(!tt_resize(&tt, 0));
    CHECK(tt.entries == NULL);

    CHECK(tt_resize(&tt, 1));
    CHECK(tt.entries != NULL);
    CHECK(tt.count > 0);
    CHECK((tt.count & (tt.count - 1)) == 0);

    tt_clear(&tt);
    TTData d;
    Move mv = make_move_encoded(12, 28, MK_DOUBLE); /* e2e4 */
    tt_store(&tt, 0x1111222233334444ULL, 6, 123, TT_EXACT, mv, 4);
    CHECK(tt_probe(&tt, 0x1111222233334444ULL, 4, &d));
    CHECK_EQ_INT(d.score, 123);
    CHECK_EQ_INT(d.depth, 6);
    CHECK_EQ_INT(d.flag, TT_EXACT);
    CHECK(d.move == mv);
    CHECK(!tt_probe(&tt, 0x1111222233334445ULL, 4, &d));

    /* Bounds/flags round-trip. */
    uint64_t key = 0xABCDEF0123456789ULL;
    tt_store(&tt, key, 5, -77, TT_UPPER, mv, 2);
    CHECK(tt_probe(&tt, key, 2, &d));
    CHECK_EQ_INT(d.score, -77);
    CHECK_EQ_INT(d.flag, TT_UPPER);
    tt_store(&tt, key, 5, 88, TT_LOWER, mv, 2);
    CHECK(tt_probe(&tt, key, 2, &d));
    CHECK_EQ_INT(d.score, 88);
    CHECK_EQ_INT(d.flag, TT_LOWER);

    /* Mate score adjustment on store/probe. */
    tt_clear(&tt);
    uint64_t km = 0x5555AAAA5555AAAAULL;
    tt_store(&tt, km, 4, MATE - 5, TT_EXACT, mv, 3);
    CHECK(tt_probe(&tt, km, 3, &d));
    CHECK_EQ_INT(d.score, MATE - 5);
    CHECK(tt_probe(&tt, km, 5, &d));
    CHECK_EQ_INT(d.score, MATE - 7);
    CHECK(tt_probe(&tt, km, 1, &d));
    CHECK_EQ_INT(d.score, MATE - 3);

    tt_clear(&tt);
    tt_store(&tt, km, 4, -MATE + 5, TT_EXACT, mv, 3);
    CHECK(tt_probe(&tt, km, 3, &d));
    CHECK_EQ_INT(d.score, -MATE + 5);
    CHECK(tt_probe(&tt, km, 5, &d));
    CHECK_EQ_INT(d.score, -MATE + 7);
    CHECK(tt_probe(&tt, km, 1, &d));
    CHECK_EQ_INT(d.score, -MATE + 3);

    /* Non-mate scores are untouched by ply adjustment. */
    tt_store(&tt, key, 4, 321, TT_EXACT, mv, 3);
    CHECK(tt_probe(&tt, key, 7, &d));
    CHECK_EQ_INT(d.score, 321);

    /* Same-key depth preference: shallower store keeps deeper score. */
    tt_clear(&tt);
    uint64_t k = 0x100;
    tt_store(&tt, k, 5, 10, TT_EXACT, mv, 0);
    tt_store(&tt, k, 2, 20, TT_EXACT, mv, 0);
    CHECK(tt_probe(&tt, k, 0, &d));
    CHECK_EQ_INT(d.score, 10);
    CHECK_EQ_INT(d.depth, 5);
    tt_store(&tt, k, 5, 30, TT_EXACT, mv, 0);
    CHECK(tt_probe(&tt, k, 0, &d));
    CHECK_EQ_INT(d.score, 30);

    /* Collision safety and generation aging: full 64-bit key is checked. */
    tt_clear(&tt);
    uint64_t k1 = 0x1234;
    uint64_t k2 = k1 + tt.count; /* same table index, different key */
    tt_store(&tt, k1, 7, 111, TT_EXACT, mv, 0);
    tt_new_search(&tt);
    tt_store(&tt, k2, 1, 222, TT_EXACT, mv, 0);
    CHECK(!tt_probe(&tt, k1, 0, &d));
    CHECK(tt_probe(&tt, k2, 0, &d));
    CHECK_EQ_INT(d.score, 222);

    /* Within one generation a deeper entry is not displaced by a shallow one. */
    tt_clear(&tt);
    tt_store(&tt, k1, 8, 333, TT_EXACT, mv, 0);
    tt_store(&tt, k2, 2, 444, TT_EXACT, mv, 0);
    CHECK(tt_probe(&tt, k1, 0, &d));
    CHECK_EQ_INT(d.score, 333);
    tt_store(&tt, k2, 9, 555, TT_EXACT, mv, 0);
    CHECK(!tt_probe(&tt, k1, 0, &d));
    CHECK(tt_probe(&tt, k2, 0, &d));
    CHECK_EQ_INT(d.score, 555);

    tt_clear(&tt);
    CHECK(!tt_probe(&tt, k2, 0, &d));
    tt_free(&tt);
    CHECK(tt.entries == NULL);
    CHECK(!tt_probe(&tt, k2, 0, &d));

    /* Resizing failure preserves the old storage. */
    CHECK(tt_resize(&tt, 1));
    TTEntry *old = tt.entries;
    CHECK(!tt_resize(&tt, (size_t)1 << 40)); /* surely too large */
    CHECK(tt.entries == old);
    tt_free(&tt);
}

/* ------------------------------------------------------------------ */
/* Evaluation                                                          */
/* ------------------------------------------------------------------ */

static void mirror_position(const Position *src, Position *dst) {
    memset(dst, 0, sizeof(*dst));
    for (int sq = 0; sq < 64; sq++) {
        dst->board[sq] = EMPTY;
    }
    for (int sq = 0; sq < 64; sq++) {
        int p = src->board[sq];
        if (p == EMPTY) continue;
        int mp = make_piece(piece_color(p) ^ 1, piece_type(p));
        dst->board[sq ^ 56] = (uint8_t)mp;
    }
    dst->side = (uint8_t)(src->side ^ 1);
    int c = 0;
    if (src->castling & CASTLE_WK) c |= CASTLE_BK;
    if (src->castling & CASTLE_WQ) c |= CASTLE_BQ;
    if (src->castling & CASTLE_BK) c |= CASTLE_WK;
    if (src->castling & CASTLE_BQ) c |= CASTLE_WQ;
    dst->castling = (uint8_t)c;
    dst->ep = (src->ep == NO_SQUARE) ? (int8_t)NO_SQUARE : (int8_t)(src->ep ^ 56);
    dst->halfmove = src->halfmove;
    dst->fullmove = src->fullmove;
    for (int sq = 0; sq < 64; sq++) {
        int p = dst->board[sq];
        if (p == EMPTY) continue;
        dst->bb[p] |= bit(sq);
        dst->color_bb[piece_color(p)] |= bit(sq);
        dst->occupied |= bit(sq);
        if (piece_type(p) == KING) {
            dst->king_sq[piece_color(p)] = (uint8_t)sq;
        }
    }
    dst->key = compute_key(dst);
    dst->ply = 0;
    dst->history[0] = dst->key;
}

static void test_eval(void) {
    const char *fens[] = {
        "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
        "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1",
        "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1",
        "r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10",
    };
    for (size_t i = 0; i < sizeof(fens) / sizeof(fens[0]); i++) {
        Position pos, mir;
        CHECK(parse_ok(fens[i], &pos));
        mirror_position(&pos, &mir);
        CHECK(position_consistent(&mir));
        int e1 = evaluate(&pos);
        int e2 = evaluate(&mir);
        CHECK_EQ_INT(e1, e2);
        CHECK(e1 > -20000 && e1 < 20000);
    }

    /* Identical material: white to move and black to move both get tempo. */
    Position white_turn, black_turn;
    CHECK(parse_ok("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1", &white_turn));
    CHECK(parse_ok("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR b KQkq - 0 1", &black_turn));
    CHECK_EQ_INT(evaluate(&white_turn), 10);
    CHECK_EQ_INT(evaluate(&black_turn), 10);

    Position up;
    CHECK(parse_ok("4k3/8/8/8/8/8/8/Q3K3 w - - 0 1", &up));
    CHECK(evaluate(&up) > 700);
    CHECK(parse_ok("4k3/8/8/8/8/8/8/Q3K3 b - - 0 1", &up));
    CHECK(evaluate(&up) < -700);

    Position pawn_up;
    CHECK(parse_ok("4k3/8/8/8/8/8/4P3/4K3 w - - 0 1", &pawn_up));
    CHECK(evaluate(&pawn_up) > 50);
    CHECK(evaluate(&pawn_up) < 300);
}

/* ------------------------------------------------------------------ */
/* Search                                                              */
/* ------------------------------------------------------------------ */

static void default_limits(SearchLimits *lim, int depth) {
    memset(lim, 0, sizeof(*lim));
    lim->max_depth = depth;
    lim->nodes_limit = 0;
    lim->soft_time_ms = -1;
    lim->hard_time_ms = -1;
    lim->infinite = false;
    lim->stop = NULL;
    lim->silent = true;
}

static void check_search_ok(Position *pos, const char *fen, int depth, Move *out_best,
                            int *out_score) {
    SearchResult sr;
    SearchLimits lim;
    default_limits(&lim, depth);
    CHECK(parse_ok(fen, pos));
    char before_fen[160], after_fen[160];
    fen_generate(pos, before_fen, sizeof(before_fen));
    uint64_t before_key = pos->key;
    tt_clear(&g_tt);
    search_start(pos, &lim, &sr);
    fen_generate(pos, after_fen, sizeof(after_fen));
    CHECK_EQ_STR(before_fen, after_fen);
    CHECK(pos->key == before_key);
    CHECK(position_consistent(pos));
    MoveList legal;
    generate_legal_moves(pos, &legal);
    if (legal.count == 0) {
        CHECK(sr.best_move == MOVE_NONE);
    } else {
        CHECK(sr.best_move != MOVE_NONE);
        CHECK(list_contains(&legal, sr.best_move));
        CHECK(sr.depth >= 1);
    }
    CHECK(sr.nodes > 0);
    if (out_best) *out_best = sr.best_move;
    if (out_score) *out_score = sr.score;
}

static char g_output_buf[8192];
static int g_output_len = 0;

static void capture_output(const char *line) {
    size_t n = strlen(line);
    if ((size_t)g_output_len + n + 1 < sizeof(g_output_buf)) {
        memcpy(g_output_buf + g_output_len, line, n);
        g_output_len += (int)n;
        g_output_buf[g_output_len] = '\0';
    }
}

static void test_search_tactics_and_limits(void) {
    Position pos;
    Move best;
    int score;

    /* Mate in 1. */
    const char *mate1 = "6k1/5ppp/8/8/8/8/5PPP/R5K1 w - - 0 1";
    check_search_ok(&pos, mate1, 3, &best, &score);
    CHECK_EQ_INT(score, MATE - 1);
    CHECK(best == parse_uci_move(&pos, "a1a8"));

    /* Mate on the 100th halfmove takes precedence over the draw claim. */
    check_search_ok(&pos, "6k1/5ppp/8/8/8/8/5PPP/R5K1 w - - 99 80", 3, &best,
                    &score);
    CHECK_EQ_INT(score, MATE - 1);

    /* Mate in 2 (verified independently as no mate in 1, forced in 3 plies). */
    const char *mate2 = "8/8/8/8/8/3K4/3Q4/k7 w - - 0 1";
    check_search_ok(&pos, mate2, 6, &best, &score);
    CHECK_EQ_INT(score, MATE - 3);
    CHECK(best != MOVE_NONE);

    /* Mate in 3 (verified independently as no mate in 1 or 2, forced in 5 plies). */
    const char *mate3 = "3Q4/6k1/8/7K/8/8/8/8 w - - 0 1";
    check_search_ok(&pos, mate3, 8, &best, &score);
    CHECK_EQ_INT(score, MATE - 5);
    CHECK(best != MOVE_NONE);

    /* Hanging queen: Nxc5 wins the queen and keeps a winning material edge. */
    const char *hanging_queen = "4k3/p6p/8/2q5/4N3/8/P6P/4K3 w - - 0 1";
    check_search_ok(&pos, hanging_queen, 4, &best, &score);
    CHECK_EQ_INT(best, parse_uci_move(&pos, "e4c5"));
    CHECK(score > 200);

    /* Info-line capture: mate score formatting and legal PV moves. */
    CHECK(parse_ok(mate1, &pos));
    SearchLimits lim;
    default_limits(&lim, 3);
    lim.silent = false;
    tt_clear(&g_tt);
    g_output_len = 0;
    g_output_buf[0] = '\0';
    search_set_output(capture_output);
    SearchResult sr;
    search_start(&pos, &lim, &sr);
    search_set_output(NULL);
    CHECK(strstr(g_output_buf, "score mate 1") != NULL);
    CHECK(strstr(g_output_buf, "info depth ") != NULL);
    CHECK(strstr(g_output_buf, " pv ") != NULL);
    /* Validate every move of the last printed PV from the root position. */
    const char *last_info = NULL;
    const char *scan = g_output_buf;
    while ((scan = strstr(scan, "info depth ")) != NULL) {
        last_info = scan;
        scan += 5;
    }
    CHECK(last_info != NULL);
    if (last_info) {
        const char *pv = strstr(last_info, " pv ");
        CHECK(pv != NULL);
        if (pv) {
            pv += 4;
            Position line_pos;
            CHECK(parse_ok(mate1, &line_pos));
            char pv_copy[1024];
            size_t idx = 0;
            while (*pv && *pv != '\n' && idx + 1 < sizeof(pv_copy)) {
                pv_copy[idx++] = *pv++;
            }
            pv_copy[idx] = '\0';
            char *save = NULL;
            char *tok = strtok_r(pv_copy, " ", &save);
            int pv_moves = 0;
            while (tok) {
                if (!apply_uci_move(&line_pos, tok)) {
                    CHECK(false);
                    break;
                }
                pv_moves++;
                tok = strtok_r(NULL, " ", &save);
            }
            CHECK(pv_moves >= 1);
        }
    }

    /* Terminal positions: checkmate and stalemate have no legal move. */
    memset(&lim, 0, sizeof(lim));
    default_limits(&lim, 4);
    CHECK(parse_ok("7k/6Q1/6K1/8/8/8/8/8 b - - 0 1", &pos));
    search_start(&pos, &lim, &sr);
    CHECK(sr.best_move == MOVE_NONE);
    CHECK_EQ_INT(sr.score, -MATE);
    CHECK_EQ_INT(sr.depth, 0);
    CHECK(parse_ok("7k/5Q2/6K1/8/8/8/8/8 b - - 0 1", &pos));
    search_start(&pos, &lim, &sr);
    CHECK(sr.best_move == MOVE_NONE);
    CHECK_EQ_INT(sr.score, 0);
    CHECK_EQ_INT(sr.depth, 0);

    /* Draw at the root (fifty-move / insufficient material / repetition). */
    const char *draws[] = {
        "4k3/8/8/8/8/8/8/R3K3 w Q - 100 80",
        "4k3/8/8/8/8/8/8/2B1K3 w - - 0 1",
    };
    for (size_t i = 0; i < sizeof(draws) / sizeof(draws[0]); i++) {
        CHECK(parse_ok(draws[i], &pos));
        search_start(&pos, &lim, &sr);
        CHECK(sr.best_move != MOVE_NONE);
        CHECK_EQ_INT(sr.score, 0);
        CHECK_EQ_INT(sr.depth, 0);
        CHECK(move_is_legal(&pos, sr.best_move));
    }
    CHECK(parse_ok("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1", &pos));
    CHECK(apply_uci_move(&pos, "g1f3"));
    CHECK(apply_uci_move(&pos, "g8f6"));
    CHECK(apply_uci_move(&pos, "f3g1"));
    CHECK(apply_uci_move(&pos, "f6g8"));
    CHECK(apply_uci_move(&pos, "g1f3"));
    CHECK(apply_uci_move(&pos, "g8f6"));
    CHECK(apply_uci_move(&pos, "f3g1"));
    CHECK(apply_uci_move(&pos, "f6g8"));
    CHECK(is_insufficient_material(&pos) == false);
    search_start(&pos, &lim, &sr);
    CHECK(sr.best_move != MOVE_NONE);
    CHECK_EQ_INT(sr.score, 0);
    CHECK_EQ_INT(sr.depth, 0);
    CHECK(move_is_legal(&pos, sr.best_move));

    /* Depth limit: startpos should finish exactly the requested depth. */
    CHECK(parse_ok("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1", &pos));
    default_limits(&lim, 3);
    tt_clear(&g_tt);
    search_start(&pos, &lim, &sr);
    CHECK(sr.depth <= 3);
    CHECK(sr.depth == 3);
    CHECK(sr.nodes > 0);
    CHECK(move_is_legal(&pos, sr.best_move));

    /* Node limit: never exceed the requested node budget. */
    default_limits(&lim, 64);
    lim.nodes_limit = 5000;
    tt_clear(&g_tt);
    search_start(&pos, &lim, &sr);
    CHECK(sr.nodes <= 5000);
    CHECK(sr.nodes > 0);
    CHECK(move_is_legal(&pos, sr.best_move));
    char fen_now[160];
    fen_generate(&pos, fen_now, sizeof(fen_now));
    CHECK_EQ_STR(fen_now, "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1");

    /* Very small node budget must still return a legal fallback move. */
    default_limits(&lim, 64);
    lim.nodes_limit = 1;
    tt_clear(&g_tt);
    search_start(&pos, &lim, &sr);
    CHECK(sr.nodes <= 1);
    CHECK(move_is_legal(&pos, sr.best_move));

    /* Hard time limit: a long depth cap with a small time budget returns. */
    default_limits(&lim, 64);
    lim.soft_time_ms = 80;
    lim.hard_time_ms = 80;
    tt_clear(&g_tt);
    int64_t t0 = now_ms();
    search_start(&pos, &lim, &sr);
    int64_t elapsed = now_ms() - t0;
    CHECK(elapsed < 1000);
    CHECK(sr.time_ms < 1000);
    CHECK(move_is_legal(&pos, sr.best_move));

    /* Pre-set stop flag: search aborts before completing a depth. */
    default_limits(&lim, 64);
    atomic_bool stop = true;
    lim.stop = &stop;
    tt_clear(&g_tt);
    t0 = now_ms();
    search_start(&pos, &lim, &sr);
    elapsed = now_ms() - t0;
    CHECK(elapsed < 200);
    CHECK_EQ_INT(sr.depth, 0);
    CHECK_EQ_INT(sr.nodes, 0);
    CHECK(move_is_legal(&pos, sr.best_move));
    lim.stop = NULL;
}

static void test_search_random_positions(void) {
    const char *fens[] = {
        "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
        "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1",
        "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1",
        "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1",
        "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8",
        "r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10",
        "3k4/3p4/8/K1P4r/8/8/8/8 b - - 0 1",
    };
    const int nfens = (int)(sizeof(fens) / sizeof(fens[0]));
    int positions_tested = 0;
    for (int trial = 0; trial < 36; trial++) {
        Position pos;
        if (!parse_ok(fens[trial % nfens], &pos)) continue;
        int steps = 4 + rng_below(24);
        for (int s = 0; s < steps; s++) {
            MoveList legal;
            generate_legal_moves(&pos, &legal);
            if (legal.count == 0) break;
            make_move(&pos, legal.moves[rng_below(legal.count)]);
        }
        char fen_before[160], fen_after[160];
        fen_generate(&pos, fen_before, sizeof(fen_before));
        uint64_t key_before = pos.key;
        SearchLimits lim;
        default_limits(&lim, 2);
        lim.nodes_limit = 20000;
        SearchResult sr;
        tt_clear(&g_tt);
        search_start(&pos, &lim, &sr);
        fen_generate(&pos, fen_after, sizeof(fen_after));
        CHECK_EQ_STR(fen_before, fen_after);
        CHECK(pos.key == key_before);
        CHECK(sr.nodes <= 20000);
        MoveList legal;
        generate_legal_moves(&pos, &legal);
        if (legal.count == 0) {
            CHECK(sr.best_move == MOVE_NONE);
        } else {
            CHECK(sr.best_move != MOVE_NONE);
            CHECK(list_contains(&legal, sr.best_move));
        }
        positions_tested++;
    }
    CHECK(positions_tested == 36);
}

int main(void) {
    init_attacks();
    init_zobrist();
    init_eval();
    tt_init(&g_tt);
    if (!tt_resize(&g_tt, 16)) {
        fprintf(stderr, "failed to allocate test TT\n");
        return 1;
    }
    search_set_output(NULL);

    test_attacks_and_zobrist();
    test_fen();
    test_make_unmake_targeted();
    test_make_unmake_random();
    test_rules();
    test_tt();
    test_eval();
    test_search_tactics_and_limits();
    test_search_random_positions();

    tt_free(&g_tt);
    printf("unit tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
