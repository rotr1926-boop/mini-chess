/*
 * Attack generation.
 *
 * Leaper attacks (pawn/knight/king) are plain lookup tables.  Sliders use
 * magic bitboards: the fixed, deterministic magic constants in magics.h were
 * produced offline by tools/gen_magics.c.  At start-up we enumerate the
 * subsets of each square's relevant occupancy mask and fill the lookup tables.
 */
#include "attacks.h"
#include "magics.h"

#include <string.h>

uint64_t knight_attacks[64];
uint64_t king_attacks[64];
uint64_t pawn_attacks[2][64];
uint64_t rook_masks[64];
uint64_t bishop_masks[64];

static int rook_shift[64];
static int bishop_shift[64];
static uint64_t rook_table[64][4096];
static uint64_t bishop_table[64][512];

static const int rook_df[4] = {1, -1, 0, 0};
static const int rook_dr[4] = {0, 0, 1, -1};
static const int bishop_df[4] = {1, -1, 1, -1};
static const int bishop_dr[4] = {1, 1, -1, -1};

static uint64_t slide_attack(int sq, uint64_t occ, const int *df, const int *dr) {
    int f = file_of(sq);
    int r = rank_of(sq);
    uint64_t attacks = 0;
    for (int d = 0; d < 4; d++) {
        int nf = f + df[d];
        int nr = r + dr[d];
        while (on_board(nf, nr)) {
            int ns = make_square(nf, nr);
            attacks |= bit(ns);
            if (occ & bit(ns)) {
                break;
            }
            nf += df[d];
            nr += dr[d];
        }
    }
    return attacks;
}

/* Squares whose occupancy can change the attack set of a slider on sq. */
static uint64_t relevant_mask(int sq, const int *df, const int *dr) {
    int f = file_of(sq);
    int r = rank_of(sq);
    uint64_t mask = 0;
    for (int d = 0; d < 4; d++) {
        int nf = f + df[d];
        int nr = r + dr[d];
        while (on_board(nf, nr)) {
            int nnf = nf + df[d];
            int nnr = nr + dr[d];
            /* The last square of a ray (the board edge) cannot block any
             * square beyond it, so it is not relevant for the table index. */
            if (!on_board(nnf, nnr)) {
                break;
            }
            mask |= bit(make_square(nf, nr));
            nf = nnf;
            nr = nnr;
        }
    }
    return mask;
}

static void init_leapers(void) {
    static const int knight_df[8] = {1, 2, 2, 1, -1, -2, -2, -1};
    static const int knight_dr[8] = {2, 1, -1, -2, -2, -1, 1, 2};
    static const int king_df[8] = {1, 1, 0, -1, -1, -1, 0, 1};
    static const int king_dr[8] = {0, 1, 1, 1, 0, -1, -1, -1};

    for (int sq = 0; sq < 64; sq++) {
        int f = file_of(sq);
        int r = rank_of(sq);
        uint64_t ka = 0, ki = 0, wa = 0, ba = 0;
        for (int i = 0; i < 8; i++) {
            int nf = f + knight_df[i], nr = r + knight_dr[i];
            if (on_board(nf, nr)) {
                ka |= bit(make_square(nf, nr));
            }
            nf = f + king_df[i];
            nr = r + king_dr[i];
            if (on_board(nf, nr)) {
                ki |= bit(make_square(nf, nr));
            }
        }
        if (on_board(f - 1, r + 1)) wa |= bit(make_square(f - 1, r + 1));
        if (on_board(f + 1, r + 1)) wa |= bit(make_square(f + 1, r + 1));
        if (on_board(f - 1, r - 1)) ba |= bit(make_square(f - 1, r - 1));
        if (on_board(f + 1, r - 1)) ba |= bit(make_square(f + 1, r - 1));
        knight_attacks[sq] = ka;
        king_attacks[sq] = ki;
        pawn_attacks[WHITE][sq] = wa;
        pawn_attacks[BLACK][sq] = ba;
    }
}

static void init_slider_tables(void) {
    for (int sq = 0; sq < 64; sq++) {
        for (int bishop = 0; bishop < 2; bishop++) {
            const int *df = bishop ? bishop_df : rook_df;
            const int *dr = bishop ? bishop_dr : rook_dr;
            uint64_t magic = bishop ? BISHOP_MAGIC[sq] : ROOK_MAGIC[sq];
            uint64_t mask = relevant_mask(sq, df, dr);
            int bits = popcount64(mask);
            int shift = 64 - bits;
            uint64_t *table = bishop ? bishop_table[sq] : rook_table[sq];
            if (bishop) {
                bishop_masks[sq] = mask;
                bishop_shift[sq] = shift;
            } else {
                rook_masks[sq] = mask;
                rook_shift[sq] = shift;
            }
            /* Enumerate all subsets of the mask (including the empty set). */
            uint64_t sub = mask;
            for (;;) {
                uint64_t idx = (sub * magic) >> shift;
                table[idx] = slide_attack(sq, sub, df, dr);
                if (sub == 0) {
                    break;
                }
                sub = (sub - 1) & mask;
            }
        }
    }
}

void init_attacks(void) {
    static bool initialized = false;
    if (initialized) {
        return;
    }
    init_leapers();
    init_slider_tables();
    initialized = true;
}

uint64_t rook_attacks(int sq, uint64_t occupied) {
    uint64_t magic = ROOK_MAGIC[sq];
    unsigned idx = (unsigned)(((occupied & rook_masks[sq]) * magic) >> rook_shift[sq]);
    return rook_table[sq][idx];
}

uint64_t bishop_attacks(int sq, uint64_t occupied) {
    uint64_t magic = BISHOP_MAGIC[sq];
    unsigned idx = (unsigned)(((occupied & bishop_masks[sq]) * magic) >> bishop_shift[sq]);
    return bishop_table[sq][idx];
}

uint64_t queen_attacks(int sq, uint64_t occupied) {
    return rook_attacks(sq, occupied) | bishop_attacks(sq, occupied);
}

bool attacks_selftest(void) {
    /* Deterministic pseudo-random occupancies plus the empty board. */
    uint64_t state = 0x243F6A8885A308D3ULL;
    for (int sq = 0; sq < 64; sq++) {
        for (int trial = 0; trial < 64; trial++) {
            uint64_t occ;
            if (trial == 0) {
                occ = 0;
            } else if (trial == 1) {
                occ = ~0ULL;
            } else {
                state ^= state << 13;
                state ^= state >> 7;
                state ^= state << 17;
                occ = state & (state >> 29) & (state << 7);
            }
            if (rook_attacks(sq, occ) != slide_attack(sq, occ, rook_df, rook_dr)) {
                return false;
            }
            if (bishop_attacks(sq, occ) != slide_attack(sq, occ, bishop_df, bishop_dr)) {
                return false;
            }
        }
    }
    return true;
}
