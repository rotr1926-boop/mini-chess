#ifndef MINI_CHESS_SEARCH_H
#define MINI_CHESS_SEARCH_H

#include "board.h"
#include "tt.h"

#include <stdatomic.h>

#define MAX_SEARCH_DEPTH 64

#define MATE 32000
#define INF 33000
#define MATE_IN_MAX (MATE - MAX_PLY)

typedef struct {
    int max_depth;          /* >= 1 */
    uint64_t nodes_limit;   /* 0 = unlimited */
    int64_t soft_time_ms;   /* -1 = none (checked between iterations) */
    int64_t hard_time_ms;   /* -1 = none (checked during search) */
    bool infinite;          /* bookkeeping; search ignores clock when no limit */
    atomic_bool *stop;      /* external stop flag (may be NULL) */
    bool silent;            /* suppress info lines (unit tests) */
} SearchLimits;

typedef struct {
    Move best_move;         /* MOVE_NONE when there is no legal move */
    int score;              /* root score, side-to-move perspective */
    int depth;              /* last completed iteration (0 = none) */
    int seldepth;
    uint64_t nodes;
    int64_t time_ms;
} SearchResult;

typedef void (*SearchOutputFn)(const char *line);

void search_set_output(SearchOutputFn fn);
/* Searches pos using the global transposition table g_tt.  pos is restored
 * exactly before returning.  Info lines are emitted after each completed
 * iteration unless limits.silent is set. */
void search_start(Position *pos, const SearchLimits *limits, SearchResult *result);

#endif /* MINI_CHESS_SEARCH_H */
