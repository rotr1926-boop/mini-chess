#ifndef MINI_CHESS_TT_H
#define MINI_CHESS_TT_H

#include "types.h"

enum {
    TT_NONE = 0,
    TT_EXACT = 1,
    TT_LOWER = 2, /* score is a lower bound (fail-high) */
    TT_UPPER = 3  /* score is an upper bound (fail-low)  */
};

/* 16-byte entry: full 64-bit key makes collisions harmless in practice, and
 * the key is always compared on probe. */
typedef struct {
    uint64_t key;
    int16_t score;
    uint16_t move;
    int8_t depth;
    uint8_t flag;
    uint8_t generation;
    uint8_t pad;
} TTEntry;

typedef struct {
    TTEntry *entries;
    size_t count;       /* power of two */
    uint8_t generation; /* bumped per search for aging */
} TT;

typedef struct {
    int score;
    int depth;
    int flag;
    Move move;
} TTData;

extern TT g_tt;

void tt_init(TT *tt);
/* Allocates the table for mb MiB (rounded down to a power-of-two entry count).
 * On allocation failure the previous table is left untouched. */
bool tt_resize(TT *tt, size_t mb);
void tt_free(TT *tt);
void tt_clear(TT *tt);
/* Call once at the start of each search; ages old entries by generation. */
void tt_new_search(TT *tt);

/* Mate scores are stored relative to the root (stored += ply for winning
 * mates, -= ply for losing mates) and converted back to the probing node's
 * ply on lookup. */
void tt_store(TT *tt, uint64_t key, int depth, int score, int flag, Move move, int ply);
bool tt_probe(const TT *tt, uint64_t key, int ply, TTData *out);

#endif /* MINI_CHESS_TT_H */
