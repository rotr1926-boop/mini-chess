#ifndef MINI_CHESS_ZOBRIST_H
#define MINI_CHESS_ZOBRIST_H

#include "types.h"

extern uint64_t zob_piece[12][64];
extern uint64_t zob_castling[16];
extern uint64_t zob_ep[8];      /* keyed by en-passant target file */
extern uint64_t zob_side;

void init_zobrist(void);

#endif /* MINI_CHESS_ZOBRIST_H */
