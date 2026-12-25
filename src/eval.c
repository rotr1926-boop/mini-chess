/*
 * Evaluation: material + tapered custom piece-square tables, bishop pair,
 * pawn structure (doubled, isolated, passed), a simple king pawn-shield term
 * in the middlegame and rook bonuses on open/semi-open files.  Everything is
 * tapered between middlegame and endgame values by remaining non-pawn
 * material, and returned from the side-to-move's perspective.
 *
 * Raw tables are written visually from rank 8 (top) to rank 1 (bottom) for
 * White; init_eval() flips them into our a1 = 0 square indexing.  Black uses
 * the vertically mirrored White table via sq ^ 56.
 */
#include "eval.h"
#include "attacks.h"

#include <string.h>

static int pst_mg[6][64];
static int pst_eg[6][64];
static uint64_t passed_masks[2][64];
static uint64_t adjacent_files[8];

static const int MG_VALUE[6] = {100, 320, 330, 500, 900, 0};
static const int EG_VALUE[6] = {120, 300, 320, 550, 950, 0};
static const int PHASE_WEIGHT[6] = {0, 1, 1, 2, 4, 0};
#define TOTAL_PHASE 24

/* Visual tables: first row is rank 8, last row is rank 1. */
static const int RAW_MG[6][64] = {
    { /* pawn */
          0,   0,   0,   0,   0,   0,   0,   0,
         50,  50,  50,  50,  50,  50,  50,  50,
         10,  10,  20,  30,  30,  20,  10,  10,
          5,   5,  10,  25,  25,  10,   5,   5,
          0,   0,   0,  20,  20,   0,   0,   0,
          5,  -5, -10,   0,   0, -10,  -5,   5,
          5,  10,  10, -20, -20,  10,  10,   5,
          0,   0,   0,   0,   0,   0,   0,   0
    },
    { /* knight */
        -50, -40, -30, -30, -30, -30, -40, -50,
        -40, -20,   0,   0,   0,   0, -20, -40,
        -30,   0,  10,  15,  15,  10,   0, -30,
        -30,   5,  15,  20,  20,  15,   5, -30,
        -30,   0,  15,  20,  20,  15,   0, -30,
        -30,   5,  10,  15,  15,  10,   5, -30,
        -40, -20,   0,   5,   5,   0, -20, -40,
        -50, -40, -30, -30, -30, -30, -40, -50
    },
    { /* bishop */
        -20, -10, -10, -10, -10, -10, -10, -20,
        -10,   0,   0,   0,   0,   0,   0, -10,
        -10,   0,   5,  10,  10,   5,   0, -10,
        -10,   5,   5,  10,  10,   5,   5, -10,
        -10,   0,  10,  10,  10,  10,   0, -10,
        -10,  10,  10,  10,  10,  10,  10, -10,
        -10,   5,   0,   0,   0,   0,   5, -10,
        -20, -10, -10, -10, -10, -10, -10, -20
    },
    { /* rook */
          0,   0,   0,   0,   0,   0,   0,   0,
          5,  10,  10,  10,  10,  10,  10,   5,
         -5,   0,   0,   0,   0,   0,   0,  -5,
         -5,   0,   0,   0,   0,   0,   0,  -5,
         -5,   0,   0,   0,   0,   0,   0,  -5,
         -5,   0,   0,   0,   0,   0,   0,  -5,
         -5,   0,   0,   0,   0,   0,   0,  -5,
          0,   0,   0,   5,   5,   0,   0,   0
    },
    { /* queen */
        -20, -10, -10,  -5,  -5, -10, -10, -20,
        -10,   0,   0,   0,   0,   0,   0, -10,
        -10,   0,   5,   5,   5,   5,   0, -10,
         -5,   0,   5,   5,   5,   5,   0,  -5,
          0,   0,   5,   5,   5,   5,   0,  -5,
        -10,   5,   5,   5,   5,   5,   0, -10,
        -10,   0,   5,   0,   0,   0,   0, -10,
        -20, -10, -10,  -5,  -5, -10, -10, -20
    },
    { /* king */
        -30, -40, -40, -50, -50, -40, -40, -30,
        -30, -40, -40, -50, -50, -40, -40, -30,
        -30, -40, -40, -50, -50, -40, -40, -30,
        -30, -40, -40, -50, -50, -40, -40, -30,
        -20, -30, -30, -40, -40, -30, -30, -20,
        -10, -20, -20, -20, -20, -20, -20, -10,
         20,  20,   0,   0,   0,   0,  20,  20,
         20,  30,  10,   0,   0,  10,  30,  20
    }
};

static const int RAW_EG[6][64] = {
    { /* pawn */
          0,   0,   0,   0,   0,   0,   0,   0,
         90,  90,  90,  90,  90,  90,  90,  90,
         50,  50,  50,  50,  50,  50,  50,  50,
         25,  25,  25,  25,  25,  25,  25,  25,
         10,  10,  10,  10,  10,  10,  10,  10,
          5,   5,   5,   5,   5,   5,   5,   5,
          0,   0,   0,   0,   0,   0,   0,   0,
          0,   0,   0,   0,   0,   0,   0,   0
    },
    { /* knight */
        -40, -30, -20, -20, -20, -20, -30, -40,
        -30, -10,   0,   5,   5,   0, -10, -30,
        -20,   0,  10,  15,  15,  10,   0, -20,
        -20,   5,  15,  20,  20,  15,   5, -20,
        -20,   0,  15,  20,  20,  15,   0, -20,
        -20,   5,  10,  15,  15,  10,   5, -20,
        -30, -10,   0,   0,   0,   0, -10, -30,
        -40, -30, -20, -20, -20, -20, -30, -40
    },
    { /* bishop */
        -20, -10, -10, -10, -10, -10, -10, -20,
        -10,   0,   0,   0,   0,   0,   0, -10,
        -10,   0,   5,   5,   5,   5,   0, -10,
        -10,   0,   5,  10,  10,   5,   0, -10,
        -10,   0,   5,  10,  10,   5,   0, -10,
        -10,   0,   5,   5,   5,   5,   0, -10,
        -10,   0,   0,   0,   0,   0,   0, -10,
        -20, -10, -10, -10, -10, -10, -10, -20
    },
    { /* rook */
          0,   0,   0,   0,   0,   0,   0,   0,
         10,  10,  10,  10,  10,  10,  10,  10,
          0,   0,   0,   0,   0,   0,   0,   0,
          0,   0,   0,   0,   0,   0,   0,   0,
          0,   0,   0,   0,   0,   0,   0,   0,
          0,   0,   0,   0,   0,   0,   0,   0,
          0,   0,   0,   0,   0,   0,   0,   0,
          0,   0,   0,   0,   0,   0,   0,   0
    },
    { /* queen */
        -10,  -5,  -5,  -5,  -5,  -5,  -5, -10,
         -5,   0,   0,   0,   0,   0,   0,  -5,
         -5,   0,   5,   5,   5,   5,   0,  -5,
         -5,   0,   5,   5,   5,   5,   0,  -5,
         -5,   0,   5,   5,   5,   5,   0,  -5,
         -5,   0,   5,   5,   5,   5,   0,  -5,
         -5,   0,   0,   0,   0,   0,   0,  -5,
        -10,  -5,  -5,  -5,  -5,  -5,  -5, -10
    },
    { /* king */
        -50, -40, -30, -20, -20, -30, -40, -50,
        -30, -20, -10,   0,   0, -10, -20, -30,
        -30, -10,  20,  30,  30,  20, -10, -30,
        -30, -10,  30,  40,  40,  30, -10, -30,
        -30, -10,  30,  40,  40,  30, -10, -30,
        -30, -10,  20,  30,  30,  20, -10, -30,
        -30, -30,   0,   0,   0,   0, -30, -30,
        -50, -30, -30, -30, -30, -30, -30, -50
    }
};

static const int PAWN_PASSED_MG[8] = {0, 5, 10, 20, 35, 60, 100, 0};
static const int PAWN_PASSED_EG[8] = {0, 10, 20, 35, 60, 100, 150, 0};

void init_eval(void) {
    static bool initialized = false;
    if (initialized) {
        return;
    }
    for (int p = 0; p < 6; p++) {
        for (int sq = 0; sq < 64; sq++) {
            int f = file_of(sq);
            int r = rank_of(sq);
            int raw = (7 - r) * 8 + f; /* visual row 0 is rank 8 */
            pst_mg[p][sq] = RAW_MG[p][raw] + MG_VALUE[p];
            pst_eg[p][sq] = RAW_EG[p][raw] + EG_VALUE[p];
        }
    }
    for (int f = 0; f < 8; f++) {
        uint64_t m = 0;
        for (int df = -1; df <= 1; df += 2) {
            int af = f + df;
            if (af >= 0 && af < 8) {
                m |= 0x0101010101010101ULL << af;
            }
        }
        adjacent_files[f] = m;
    }
    for (int sq = 0; sq < 64; sq++) {
        int f = file_of(sq);
        int r = rank_of(sq);
        uint64_t white_ahead = 0;
        uint64_t black_ahead = 0;
        for (int df = -1; df <= 1; df++) {
            int af = f + df;
            if (af < 0 || af > 7) {
                continue;
            }
            for (int rr = r + 1; rr < 8; rr++) {
                white_ahead |= bit(make_square(af, rr));
            }
            for (int rr = r - 1; rr >= 0; rr--) {
                black_ahead |= bit(make_square(af, rr));
            }
        }
        passed_masks[WHITE][sq] = white_ahead;
        passed_masks[BLACK][sq] = black_ahead;
    }
    initialized = true;
}

int evaluate(const Position *pos) {
    int mg[2] = {0, 0};
    int eg[2] = {0, 0};
    int phase = 0;

    for (int p = 0; p < 6; p++) {
        for (int color = 0; color < 2; color++) {
            uint64_t bb = pos->bb[make_piece(color, p)];
            if (PHASE_WEIGHT[p] != 0) {
                phase += popcount64(bb) * PHASE_WEIGHT[p];
            }
            while (bb) {
                int sq = lsb_index(bb);
                bb &= bb - 1;
                int idx = (color == WHITE) ? sq : (sq ^ 56);
                mg[color] += pst_mg[p][idx];
                eg[color] += pst_eg[p][idx];
            }
        }
    }
    if (phase > TOTAL_PHASE) {
        phase = TOTAL_PHASE;
    }

    int bonus_mg = 0;
    int bonus_eg = 0;

    /* Bishop pair. */
    if (popcount64(pos->bb[WB]) >= 2) {
        bonus_mg += 30;
        bonus_eg += 45;
    }
    if (popcount64(pos->bb[BB]) >= 2) {
        bonus_mg -= 30;
        bonus_eg -= 45;
    }

    /* Pawn structure and rook files per side. */
    for (int color = 0; color < 2; color++) {
        int sign = (color == WHITE) ? 1 : -1;
        uint64_t own_pawns = pos->bb[make_piece(color, PAWN)];
        uint64_t opp_pawns = pos->bb[make_piece(color ^ 1, PAWN)];

        int p_mg = 0;
        int p_eg = 0;
        for (int f = 0; f < 8; f++) {
            int cnt = popcount64(own_pawns & (0x0101010101010101ULL << f));
            if (cnt > 1) {
                p_mg -= 12 * (cnt - 1);
                p_eg -= 20 * (cnt - 1);
            }
        }
        uint64_t pawns = own_pawns;
        while (pawns) {
            int sq = lsb_index(pawns);
            pawns &= pawns - 1;
            int f = file_of(sq);
            if ((adjacent_files[f] & own_pawns) == 0) {
                p_mg -= 15;
                p_eg -= 20;
            }
            if ((passed_masks[color][sq] & opp_pawns) == 0) {
                int rel = (color == WHITE) ? rank_of(sq) : 7 - rank_of(sq);
                p_mg += PAWN_PASSED_MG[rel];
                p_eg += PAWN_PASSED_EG[rel];
            }
        }
        bonus_mg += sign * p_mg;
        bonus_eg += sign * p_eg;

        /* Rooks on open / semi-open files. */
        uint64_t rooks = pos->bb[make_piece(color, ROOK)];
        int r_mg = 0;
        int r_eg = 0;
        while (rooks) {
            int sq = lsb_index(rooks);
            rooks &= rooks - 1;
            uint64_t file_mask = 0x0101010101010101ULL << file_of(sq);
            if ((own_pawns & file_mask) == 0) {
                if ((opp_pawns & file_mask) == 0) {
                    r_mg += 12;
                    r_eg += 8;
                } else {
                    r_mg += 6;
                    r_eg += 4;
                }
            }
        }
        bonus_mg += sign * r_mg;
        bonus_eg += sign * r_eg;

        /* King pawn shield (middlegame only). */
        int ksq = pos->king_sq[color];
        int kf = file_of(ksq);
        int kr = rank_of(ksq);
        int dir = (color == WHITE) ? 1 : -1;
        int shield = 0;
        for (int df = -1; df <= 1; df++) {
            int f = kf + df;
            if (f < 0 || f > 7) {
                continue;
            }
            int found = 0;
            for (int step = 1; step <= 2; step++) {
                int rr = kr + dir * step;
                if (rr < 0 || rr > 7) {
                    break;
                }
                if (pos->board[make_square(f, rr)] == make_piece(color, PAWN)) {
                    shield += (step == 1) ? 12 : 6;
                    found = 1;
                    break;
                }
            }
            if (!found) {
                shield -= 8;
            }
        }
        bonus_mg += sign * shield;
    }

    int mg_score = (mg[WHITE] - mg[BLACK]) + bonus_mg;
    int eg_score = (eg[WHITE] - eg[BLACK]) + bonus_eg;
    int score = (mg_score * phase + eg_score * (TOTAL_PHASE - phase)) / TOTAL_PHASE;
    if (pos->side == BLACK) {
        score = -score;
    }
    score += 10; /* side-to-move tempo */
    return score;
}
