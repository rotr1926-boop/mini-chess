#ifndef MINI_CHESS_BOARD_H
#define MINI_CHESS_BOARD_H

#include "types.h"

#include <stdio.h>

/*
 * Undo information for one irreversible/semi-irreversible step.  It is written
 * at undo[ply] before the move and consumed by unmake_move after decrementing
 * ply.  The Zobrist key is restored from here (and verified against a fresh
 * recomputation in tests); board pieces are restored by reversing the move.
 */
typedef struct {
    uint64_t key;
    Move move;
    uint8_t moved;      /* moved piece (before promotion) */
    uint8_t captured;   /* captured piece or EMPTY */
    uint8_t castling;   /* rights before the move */
    int8_t ep;          /* en-passant square before the move */
    int halfmove;       /* halfmove clock before the move */
} Undo;

typedef struct Position {
    uint8_t board[64];      /* piece codes, EMPTY for empty squares */
    uint64_t bb[12];        /* one bitboard per piece code */
    uint64_t color_bb[2];   /* all white / all black pieces */
    uint64_t occupied;      /* all pieces */
    uint8_t side;           /* side to move */
    uint8_t castling;       /* CASTLE_* bits */
    int8_t ep;              /* NO_SQUARE or en-passant target square */
    uint8_t king_sq[2];
    int halfmove;           /* plies since last pawn move or capture */
    int fullmove;           /* starts at 1, incremented after black moves */
    uint64_t key;
    int ply;                /* half-moves from the base position */
    uint64_t history[MAX_HISTORY]; /* history[ply] = key after ply moves */
    Undo undo[MAX_HISTORY];        /* undo[ply - 1] for the last move */
} Position;

/* FEN parsing: returns true on success.  On failure writes a clear message
 * into err (when err != NULL and errsz > 0) and returns false.  Accepts the
 * standard six-field FEN and also 4/5-field FENs with defaulted clocks. */
bool fen_parse(const char *fen, Position *pos, char *err, size_t errsz);
void fen_generate(const Position *pos, char *buf, size_t bufsize);
/* Start position; returns false only if the built-in FEN were broken. */
bool position_startpos(Position *pos);

uint64_t compute_key(const Position *pos);

void make_move(Position *pos, Move m);
void unmake_move(Position *pos, Move m);
void make_null_move(Position *pos);
void unmake_null_move(Position *pos);

bool is_square_attacked(const Position *pos, int sq, int by_color);
bool in_check(const Position *pos, int color);

/* Number of occurrences of the current position key (including the current
 * one) within the reversible history window given by the halfmove clock. */
int position_repetition_count(const Position *pos);
/* Twofold repetition: the current position occurred earlier.  The search
 * treats this as a draw (standard zero-window repetition pruning). */
bool position_is_repetition(const Position *pos);
/* Threefold repetition: the current position occurred at least three times. */
bool position_is_threefold(const Position *pos);

bool is_insufficient_material(const Position *pos);

#endif /* MINI_CHESS_BOARD_H */
