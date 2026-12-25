#ifndef MINI_CHESS_MOVEGEN_H
#define MINI_CHESS_MOVEGEN_H

#include "board.h"

typedef struct {
    Move moves[MAX_MOVES];
    int count;
} MoveList;

/* Pseudo-legal move generation: all moves, and a captures/promotions subset
 * for quiescence search.  Legality (own king safety) is checked by the
 * caller after making the move, or via move_is_legal(). */
void generate_moves(const Position *pos, MoveList *list);
void generate_captures(const Position *pos, MoveList *list);

bool move_is_legal(Position *pos, Move m);
void generate_legal_moves(Position *pos, MoveList *list);

uint64_t perft(Position *pos, int depth);

/* UCI coordinate notation, e.g. e2e4 or e7e8q.  parse_uci_move returns
 * MOVE_NONE unless the move is both pseudo-legal and fully legal. */
Move parse_uci_move(const Position *pos, const char *str);
void move_to_uci(Move m, char out[8]);
/* Applies a legal UCI move, returning false without changing pos otherwise. */
bool apply_uci_move(Position *pos, const char *str);

static inline bool move_is_capture(const Position *pos, Move m) {
    return move_kind(m) == MK_EP || pos->board[move_to(m)] != EMPTY;
}

#endif /* MINI_CHESS_MOVEGEN_H */
