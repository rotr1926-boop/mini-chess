#include "tt.h"

#include <stdlib.h>
#include <string.h>

#define MATE_SCORE 32000
#define MAX_MATE_PLY 128

TT g_tt;

void tt_init(TT *tt) {
    tt->entries = NULL;
    tt->count = 0;
    tt->generation = 0;
}

bool tt_resize(TT *tt, size_t mb) {
    /* UCI exposes 1..4096 MiB; reject anything outside that range before
     * multiplying so an absurd request can never overflow or be attempted. */
    if (mb == 0 || mb > 4096) {
        return false;
    }
    size_t bytes = mb * 1024ULL * 1024ULL;
    size_t want = bytes / sizeof(TTEntry);
    if (want == 0) {
        return false;
    }
    size_t count = 1;
    while ((count << 1) <= want) {
        count <<= 1;
    }
    TTEntry *entries = calloc(count, sizeof(TTEntry));
    if (!entries) {
        return false;
    }
    free(tt->entries);
    tt->entries = entries;
    tt->count = count;
    tt->generation = 1;
    return true;
}

void tt_free(TT *tt) {
    free(tt->entries);
    tt->entries = NULL;
    tt->count = 0;
    tt->generation = 0;
}

void tt_clear(TT *tt) {
    if (tt->entries && tt->count) {
        memset(tt->entries, 0, tt->count * sizeof(TTEntry));
    }
    tt->generation = 1;
}

void tt_new_search(TT *tt) {
    tt->generation++;
    if (tt->generation == 0) {
        /* Generation wrapped after 255 searches: reset once so old entries
         * cannot be mistaken for fresh ones. */
        if (tt->entries && tt->count) {
            memset(tt->entries, 0, tt->count * sizeof(TTEntry));
        }
        tt->generation = 1;
    }
}

static int encode_mate_for_store(int score, int ply) {
    if (score >= MATE_SCORE - MAX_MATE_PLY) {
        return score + ply;
    }
    if (score <= -MATE_SCORE + MAX_MATE_PLY) {
        return score - ply;
    }
    return score;
}

static int decode_mate_from_probe(int score, int ply) {
    if (score >= MATE_SCORE - MAX_MATE_PLY) {
        return score - ply;
    }
    if (score <= -MATE_SCORE + MAX_MATE_PLY) {
        return score + ply;
    }
    return score;
}

void tt_store(TT *tt, uint64_t key, int depth, int score, int flag, Move move, int ply) {
    if (!tt->entries || tt->count == 0) {
        return;
    }
    size_t idx = (size_t)key & (tt->count - 1);
    TTEntry *e = &tt->entries[idx];
    int stored = encode_mate_for_store(score, ply);
    if (stored > 32000) stored = 32000;
    if (stored < -32000) stored = -32000;

    if (e->key == key) {
        if (depth >= e->depth) {
            e->score = (int16_t)stored;
            e->move = move;
            e->depth = (int8_t)depth;
            e->flag = (uint8_t)flag;
            e->generation = tt->generation;
        } else if (move != MOVE_NONE) {
            /* Deeper entry keeps its bounds but can still donate a move. */
            e->move = move;
        }
        return;
    }
    /* Empty slot, entry from an older search, or shallower entry: replace. */
    if (e->flag == TT_NONE || e->generation != tt->generation || depth >= e->depth) {
        e->key = key;
        e->score = (int16_t)stored;
        e->move = move;
        e->depth = (int8_t)depth;
        e->flag = (uint8_t)flag;
        e->generation = tt->generation;
        e->pad = 0;
    }
}

bool tt_probe(const TT *tt, uint64_t key, int ply, TTData *out) {
    if (!tt->entries || tt->count == 0) {
        return false;
    }
    size_t idx = (size_t)key & (tt->count - 1);
    const TTEntry *e = &tt->entries[idx];
    if (e->flag == TT_NONE || e->key != key) {
        return false;
    }
    out->score = decode_mate_from_probe(e->score, ply);
    out->depth = e->depth;
    out->flag = e->flag;
    out->move = e->move;
    return true;
}
