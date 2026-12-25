/*
 * Zobrist hashing.
 *
 * All keys are produced at start-up by splitmix64 from fixed seeds, so the
 * hash values are identical on every run and on every platform.  A position
 * key XORs:
 *   - one key per piece on its square,
 *   - the castling-rights key (indexed by the 4-bit rights mask),
 *   - the en-passant file key when an en-passant target square is set,
 *   - the side-to-move key for black.
 *
 * The incremental key maintained by make_move/unmake_move is checked against
 * a from-scratch recomputation in the unit tests.
 */
#include "zobrist.h"

uint64_t zob_piece[12][64];
uint64_t zob_castling[16];
uint64_t zob_ep[8];
uint64_t zob_side;

static uint64_t rng_state;

static uint64_t splitmix64(void) {
    uint64_t z = (rng_state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static uint64_t next_key(void) {
    uint64_t v = splitmix64();
    return v ? v : 1; /* zero keys would defeat the "empty entry" convention */
}

void init_zobrist(void) {
    static bool initialized = false;
    if (initialized) {
        return;
    }
    rng_state = 0x6A09E667F3BCC909ULL;
    for (int p = 0; p < 12; p++) {
        for (int sq = 0; sq < 64; sq++) {
            zob_piece[p][sq] = next_key();
        }
    }
    for (int c = 0; c < 16; c++) {
        zob_castling[c] = next_key();
    }
    for (int f = 0; f < 8; f++) {
        zob_ep[f] = next_key();
    }
    zob_side = next_key();
    initialized = true;
}
