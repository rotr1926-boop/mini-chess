#ifndef MINI_CHESS_ATTACKS_H
#define MINI_CHESS_ATTACKS_H

#include "types.h"

extern uint64_t knight_attacks[64];
extern uint64_t king_attacks[64];
/* pawn_attacks[color][sq]: squares attacked by a pawn of `color` on `sq`. */
extern uint64_t pawn_attacks[2][64];

extern uint64_t rook_masks[64];
extern uint64_t bishop_masks[64];

void init_attacks(void);

uint64_t rook_attacks(int sq, uint64_t occupied);
uint64_t bishop_attacks(int sq, uint64_t occupied);
uint64_t queen_attacks(int sq, uint64_t occupied);

/* Cross-checks every magic table entry against straightforward ray walking. */
bool attacks_selftest(void);

#endif /* MINI_CHESS_ATTACKS_H */
