/*
 * Pseudo-legal move generation, legal filtering, perft and UCI move syntax.
 *
 * Generators emit moves without checking whether they leave the mover's king
 * in check.  Making the move and testing the king square catches pins,
 * en-passant discovered checks and illegal check evasions uniformly; castling
 * safety is checked while generating because it is not expressible as a
 * simple "move king and test" rule (transit squares matter too).
 */
#include "movegen.h"
#include "attacks.h"

#include <ctype.h>
#include <string.h>

static inline void add_move(MoveList *list, int from, int to, int kind) {
    if (list->count < MAX_MOVES) {
        list->moves[list->count++] = make_move_encoded(from, to, kind);
    }
}

static inline void add_promotions(MoveList *list, int from, int to) {
    for (int type = KNIGHT; type <= QUEEN; type++) {
        add_move(list, from, to, 3 + type);
    }
}

static void generate_internal(const Position *pos, MoveList *list, bool captures_only) {
    list->count = 0;
    int us = pos->side;
    int them = us ^ 1;
    uint64_t own = pos->color_bb[us];
    uint64_t enemy = pos->color_bb[them];
    uint64_t occ = pos->occupied;

    /* Pawns. */
    uint64_t pawns = pos->bb[make_piece(us, PAWN)];
    int up = (us == WHITE) ? 8 : -8;
    int start_rank = (us == WHITE) ? 1 : 6;
    int promo_rank = (us == WHITE) ? 7 : 0;
    while (pawns) {
        int from = lsb_index(pawns);
        pawns &= pawns - 1;
        int to = from + up;
        if (to >= 0 && to < 64) {
            if (pos->board[to] == EMPTY) {
                if (rank_of(to) == promo_rank) {
                    add_promotions(list, from, to);
                } else if (!captures_only) {
                    add_move(list, from, to, MK_QUIET);
                }
                /* Double push (only from the pawn's initial rank). */
                if (!captures_only && rank_of(from) == start_rank) {
                    int to2 = from + 2 * up;
                    if (pos->board[to2] == EMPTY) {
                        add_move(list, from, to2, MK_DOUBLE);
                    }
                }
            }
            uint64_t caps = pawn_attacks[us][from] & enemy;
            while (caps) {
                int cto = lsb_index(caps);
                caps &= caps - 1;
                if (rank_of(cto) == promo_rank) {
                    add_promotions(list, from, cto);
                } else {
                    add_move(list, from, cto, MK_QUIET);
                }
            }
        }
        /* En-passant capture; target must be empty and the jumped pawn present. */
        if (pos->ep != NO_SQUARE && (pawn_attacks[us][from] & bit(pos->ep))) {
            int cap_sq = pos->ep + (us == WHITE ? -8 : 8);
            if (pos->board[cap_sq] == make_piece(them, PAWN) &&
                pos->board[pos->ep] == EMPTY) {
                add_move(list, from, pos->ep, MK_EP);
            }
        }
    }

    /* Knights. */
    uint64_t pieces = pos->bb[make_piece(us, KNIGHT)];
    while (pieces) {
        int from = lsb_index(pieces);
        pieces &= pieces - 1;
        uint64_t targets = knight_attacks[from] & ~own;
        if (captures_only) {
            targets &= enemy;
        }
        while (targets) {
            int to = lsb_index(targets);
            targets &= targets - 1;
            add_move(list, from, to, MK_QUIET);
        }
    }

    /* Bishops, rooks and queens. */
    for (int type = BISHOP; type <= QUEEN; type++) {
        pieces = pos->bb[make_piece(us, type)];
        while (pieces) {
            int from = lsb_index(pieces);
            pieces &= pieces - 1;
            uint64_t attacks;
            if (type == BISHOP) {
                attacks = bishop_attacks(from, occ);
            } else if (type == ROOK) {
                attacks = rook_attacks(from, occ);
            } else {
                attacks = queen_attacks(from, occ);
            }
            uint64_t targets = attacks & ~own;
            if (captures_only) {
                targets &= enemy;
            }
            while (targets) {
                int to = lsb_index(targets);
                targets &= targets - 1;
                add_move(list, from, to, MK_QUIET);
            }
        }
    }

    /* King. */
    int ksq = pos->king_sq[us];
    uint64_t ktargets = king_attacks[ksq] & ~own;
    if (captures_only) {
        ktargets &= enemy;
    }
    while (ktargets) {
        int to = lsb_index(ktargets);
        ktargets &= ktargets - 1;
        add_move(list, ksq, to, MK_QUIET);
    }

    /* Castling: rights intact, path empty, king not in check, and neither the
     * transit square nor the destination attacked by the opponent. */
    if (!captures_only) {
        if (us == WHITE) {
            if ((pos->castling & CASTLE_WK) &&
                pos->board[4] == WK && pos->board[7] == WR &&
                pos->board[5] == EMPTY && pos->board[6] == EMPTY &&
                !is_square_attacked(pos, 4, BLACK) &&
                !is_square_attacked(pos, 5, BLACK) &&
                !is_square_attacked(pos, 6, BLACK)) {
                add_move(list, 4, 6, MK_CASTLE);
            }
            if ((pos->castling & CASTLE_WQ) &&
                pos->board[4] == WK && pos->board[0] == WR &&
                pos->board[1] == EMPTY && pos->board[2] == EMPTY &&
                pos->board[3] == EMPTY &&
                !is_square_attacked(pos, 4, BLACK) &&
                !is_square_attacked(pos, 3, BLACK) &&
                !is_square_attacked(pos, 2, BLACK)) {
                add_move(list, 4, 2, MK_CASTLE);
            }
        } else {
            if ((pos->castling & CASTLE_BK) &&
                pos->board[60] == BK && pos->board[63] == BR &&
                pos->board[61] == EMPTY && pos->board[62] == EMPTY &&
                !is_square_attacked(pos, 60, WHITE) &&
                !is_square_attacked(pos, 61, WHITE) &&
                !is_square_attacked(pos, 62, WHITE)) {
                add_move(list, 60, 62, MK_CASTLE);
            }
            if ((pos->castling & CASTLE_BQ) &&
                pos->board[60] == BK && pos->board[56] == BR &&
                pos->board[57] == EMPTY && pos->board[58] == EMPTY &&
                pos->board[59] == EMPTY &&
                !is_square_attacked(pos, 60, WHITE) &&
                !is_square_attacked(pos, 59, WHITE) &&
                !is_square_attacked(pos, 58, WHITE)) {
                add_move(list, 60, 58, MK_CASTLE);
            }
        }
    }
}

void generate_moves(const Position *pos, MoveList *list) {
    generate_internal(pos, list, false);
}

void generate_captures(const Position *pos, MoveList *list) {
    generate_internal(pos, list, true);
}

bool move_is_legal(Position *pos, Move m) {
    int side = pos->side;
    make_move(pos, m);
    /* After making the move pos->side is the opponent (the attacker). */
    bool legal = !is_square_attacked(pos, pos->king_sq[side], pos->side);
    unmake_move(pos, m);
    return legal;
}

void generate_legal_moves(Position *pos, MoveList *list) {
    list->count = 0;
    MoveList pseudo;
    generate_moves(pos, &pseudo);
    int n = pseudo.count;
    for (int i = 0; i < n; i++) {
        if (move_is_legal(pos, pseudo.moves[i])) {
            list->moves[list->count++] = pseudo.moves[i];
        }
    }
}

uint64_t perft(Position *pos, int depth) {
    if (depth <= 0) {
        return 1;
    }
    MoveList list;
    generate_moves(pos, &list);
    int side = pos->side;
    uint64_t nodes = 0;
    for (int i = 0; i < list.count; i++) {
        Move m = list.moves[i];
        make_move(pos, m);
        if (!is_square_attacked(pos, pos->king_sq[side], pos->side)) {
            if (depth == 1) {
                nodes++;
            } else {
                nodes += perft(pos, depth - 1);
            }
        }
        unmake_move(pos, m);
    }
    return nodes;
}

static int promo_char_to_type(char c) {
    switch (tolower((unsigned char)c)) {
    case 'n': return KNIGHT;
    case 'b': return BISHOP;
    case 'r': return ROOK;
    case 'q': return QUEEN;
    default: return -1;
    }
}

Move parse_uci_move(const Position *pos, const char *str) {
    if (!str || strlen(str) < 4 || strlen(str) > 5) {
        return MOVE_NONE;
    }
    int ff = tolower((unsigned char)str[0]) - 'a';
    int fr = str[1] - '1';
    int tf = tolower((unsigned char)str[2]) - 'a';
    int tr = str[3] - '1';
    if (ff < 0 || ff > 7 || fr < 0 || fr > 7 ||
        tf < 0 || tf > 7 || tr < 0 || tr > 7) {
        return MOVE_NONE;
    }
    int from = make_square(ff, fr);
    int to = make_square(tf, tr);
    if (from == to) {
        return MOVE_NONE;
    }
    int promo = 0;
    if (str[4] != '\0') {
        promo = promo_char_to_type(str[4]);
        if (promo < 0) {
            return MOVE_NONE;
        }
    }

    MoveList list;
    generate_moves(pos, &list);
    for (int i = 0; i < list.count; i++) {
        Move m = list.moves[i];
        if (move_from(m) != from || move_to(m) != to) {
            continue;
        }
        if (promo != 0) {
            if (!move_is_promo(m) || move_promo_type(m) != promo) {
                continue;
            }
        } else if (move_is_promo(m)) {
            continue;
        }
        Position tmp = *pos;
        int side = pos->side;
        make_move(&tmp, m);
        if (is_square_attacked(&tmp, tmp.king_sq[side], tmp.side)) {
            continue;
        }
        return m;
    }
    return MOVE_NONE;
}

void move_to_uci(Move m, char out[8]) {
    if (m == MOVE_NONE) {
        strcpy(out, "0000");
        return;
    }
    int from = move_from(m);
    int to = move_to(m);
    out[0] = (char)('a' + file_of(from));
    out[1] = (char)('1' + rank_of(from));
    out[2] = (char)('a' + file_of(to));
    out[3] = (char)('1' + rank_of(to));
    int len = 4;
    if (move_is_promo(m)) {
        static const char promo_chars[6] = " nbrq";
        out[4] = promo_chars[move_promo_type(m)];
        len = 5;
    }
    out[len] = '\0';
}

bool apply_uci_move(Position *pos, const char *str) {
    Move m = parse_uci_move(pos, str);
    if (m == MOVE_NONE) {
        return false;
    }
    make_move(pos, m);
    return true;
}
