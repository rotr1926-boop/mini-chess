#ifndef MINI_CHESS_EVAL_H
#define MINI_CHESS_EVAL_H

#include "board.h"

/* Initializes the packed piece-square tables.  Call after init_attacks(). */
void init_eval(void);
/* Static evaluation in centipawns from the side-to-move's point of view. */
int evaluate(const Position *pos);

#endif /* MINI_CHESS_EVAL_H */
