/*
 * Position representation, FEN I/O, Zobrist maintenance, make/unmake and rule
 * helpers (repetition, insufficient material, attack tests).
 */
#include "board.h"
#include "attacks.h"
#include "zobrist.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* Set castling rights to drop when a piece moves from or is captured on sq. */
static inline int castling_rights_after(int rights, int sq) {
    switch (sq) {
    case 0:  return rights & ~CASTLE_WQ;               /* a1 */
    case 4:  return rights & ~(CASTLE_WK | CASTLE_WQ); /* e1 */
    case 7:  return rights & ~CASTLE_WK;               /* h1 */
    case 56: return rights & ~CASTLE_BQ;               /* a8 */
    case 60: return rights & ~(CASTLE_BK | CASTLE_BQ); /* e8 */
    case 63: return rights & ~CASTLE_BK;               /* h8 */
    default: return rights;
    }
}

static char piece_to_char(int piece) {
    static const char *chars = "PNBRQKpnbrqk";
    return chars[piece];
}

static int char_to_piece(char c) {
    switch (c) {
    case 'P': return WP;
    case 'N': return WN;
    case 'B': return WB;
    case 'R': return WR;
    case 'Q': return WQ;
    case 'K': return WK;
    case 'p': return BP;
    case 'n': return BN;
    case 'b': return BB;
    case 'r': return BR;
    case 'q': return BQ;
    case 'k': return BK;
    default: return -1;
    }
}

uint64_t compute_key(const Position *pos) {
    uint64_t key = 0;
    for (int sq = 0; sq < 64; sq++) {
        int p = pos->board[sq];
        if (p != EMPTY) {
            key ^= zob_piece[p][sq];
        }
    }
    key ^= zob_castling[pos->castling];
    if (pos->ep != NO_SQUARE) {
        key ^= zob_ep[file_of(pos->ep)];
    }
    if (pos->side == BLACK) {
        key ^= zob_side;
    }
    return key;
}

static bool fen_fail(char *err, size_t errsz, const char *msg) {
    if (err && errsz) {
        snprintf(err, errsz, "%s", msg);
    }
    return false;
}

/* Strict unsigned decimal parser with a range check. */
static bool parse_uint_field(const char *s, long long lo, long long hi, long long *out) {
    if (!s || *s == '\0') {
        return false;
    }
    long long value = 0;
    for (const char *p = s; *p; p++) {
        if (!isdigit((unsigned char)*p)) {
            return false;
        }
        value = value * 10 + (*p - '0');
        if (value > hi) {
            return false;
        }
    }
    if (value < lo || value > hi) {
        return false;
    }
    *out = value;
    return true;
}

bool position_startpos(Position *pos) {
    char err[128];
    return fen_parse("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
                     pos, err, sizeof(err));
}

bool fen_parse(const char *fen, Position *pos, char *err, size_t errsz) {
    if (!pos) {
        return false;
    }
    memset(pos, 0, sizeof(*pos));
    for (int sq = 0; sq < 64; sq++) {
        pos->board[sq] = EMPTY;
    }
    pos->ep = (int8_t)NO_SQUARE;
    if (!fen) {
        return fen_fail(err, errsz, "FEN is NULL");
    }
    if (strlen(fen) >= 512) {
        return fen_fail(err, errsz, "FEN is too long");
    }

    /* Split into at most six whitespace-separated fields. */
    char buf[512];
    memcpy(buf, fen, strlen(fen) + 1);
    char *fields[7];
    int nfields = 0;
    char *p = buf;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) {
            p++;
        }
        if (!*p) {
            break;
        }
        if (nfields >= 7) {
            return fen_fail(err, errsz, "too many FEN fields");
        }
        fields[nfields++] = p;
        while (*p && !isspace((unsigned char)*p)) {
            p++;
        }
        if (*p) {
            *p++ = '\0';
        }
    }
    if (nfields < 4) {
        return fen_fail(err, errsz, "FEN must contain at least 4 fields");
    }
    if (nfields > 6) {
        return fen_fail(err, errsz, "too many FEN fields");
    }

    /* 1. Board placement. */
    int rank = 7;
    int file = 0;
    int prev_digit = 0;
    for (const char *q = fields[0]; *q; q++) {
        char c = *q;
        if (c == '/') {
            if (file != 8) {
                return fen_fail(err, errsz, "FEN rank does not contain 8 files");
            }
            rank--;
            if (rank < 0) {
                return fen_fail(err, errsz, "FEN board has too many ranks");
            }
            file = 0;
            prev_digit = 0;
        } else if (c >= '1' && c <= '8') {
            if (prev_digit) {
                return fen_fail(err, errsz, "consecutive digits in FEN board");
            }
            int n = c - '0';
            if (file + n > 8) {
                return fen_fail(err, errsz, "FEN rank has more than 8 files");
            }
            file += n;
            prev_digit = 1;
        } else {
            int piece = char_to_piece(c);
            if (piece < 0) {
                return fen_fail(err, errsz, "invalid character in FEN board");
            }
            if (file >= 8) {
                return fen_fail(err, errsz, "FEN rank has more than 8 files");
            }
            pos->board[rank * 8 + file] = (uint8_t)piece;
            file++;
            prev_digit = 0;
        }
    }
    if (rank != 0 || file != 8) {
        return fen_fail(err, errsz, "FEN board must have 8 ranks of 8 files");
    }

    /* 1b. Material sanity. */
    int counts[2][6];
    memset(counts, 0, sizeof(counts));
    for (int sq = 0; sq < 64; sq++) {
        int piece = pos->board[sq];
        if (piece == EMPTY) {
            continue;
        }
        int color = piece_color(piece);
        int type = piece_type(piece);
        counts[color][type]++;
        if (type == PAWN && (rank_of(sq) == 0 || rank_of(sq) == 7)) {
            return fen_fail(err, errsz, "pawn on back rank");
        }
    }
    for (int color = 0; color < 2; color++) {
        if (counts[color][KING] != 1) {
            return fen_fail(err, errsz, "FEN must contain exactly one king per side");
        }
        if (counts[color][PAWN] > 8) {
            return fen_fail(err, errsz, "more than 8 pawns for one side");
        }
        int total = 0;
        for (int t = 0; t < 6; t++) {
            total += counts[color][t];
        }
        if (total > 16) {
            return fen_fail(err, errsz, "more than 16 pieces for one side");
        }
        /* Every piece beyond the initial complement needs a promoted pawn. */
        int extra = 0;
        if (counts[color][QUEEN] > 1) extra += counts[color][QUEEN] - 1;
        if (counts[color][ROOK] > 2) extra += counts[color][ROOK] - 2;
        if (counts[color][BISHOP] > 2) extra += counts[color][BISHOP] - 2;
        if (counts[color][KNIGHT] > 2) extra += counts[color][KNIGHT] - 2;
        if (extra > 8 - counts[color][PAWN]) {
            return fen_fail(err, errsz, "impossible piece counts (too many promoted pieces)");
        }
    }

    /* 2. Side to move. */
    if (strcmp(fields[1], "w") == 0) {
        pos->side = WHITE;
    } else if (strcmp(fields[1], "b") == 0) {
        pos->side = BLACK;
    } else {
        return fen_fail(err, errsz, "invalid side to move (expected w or b)");
    }

    /* 3. Castling availability. */
    int rights = 0;
    if (strcmp(fields[2], "-") == 0) {
        rights = 0;
    } else {
        for (const char *q = fields[2]; *q; q++) {
            int bitmask;
            switch (*q) {
            case 'K': bitmask = CASTLE_WK; break;
            case 'Q': bitmask = CASTLE_WQ; break;
            case 'k': bitmask = CASTLE_BK; break;
            case 'q': bitmask = CASTLE_BQ; break;
            default:
                return fen_fail(err, errsz, "invalid castling field");
            }
            if (rights & bitmask) {
                return fen_fail(err, errsz, "duplicate castling right");
            }
            rights |= bitmask;
        }
    }
    if ((rights & CASTLE_WK) &&
        !(pos->board[4] == WK && pos->board[7] == WR)) {
        return fen_fail(err, errsz, "castling right K requires white king on e1 and rook on h1");
    }
    if ((rights & CASTLE_WQ) &&
        !(pos->board[4] == WK && pos->board[0] == WR)) {
        return fen_fail(err, errsz, "castling right Q requires white king on e1 and rook on a1");
    }
    if ((rights & CASTLE_BK) &&
        !(pos->board[60] == BK && pos->board[63] == BR)) {
        return fen_fail(err, errsz, "castling right k requires black king on e8 and rook on h8");
    }
    if ((rights & CASTLE_BQ) &&
        !(pos->board[60] == BK && pos->board[56] == BR)) {
        return fen_fail(err, errsz, "castling right q requires black king on e8 and rook on a8");
    }
    pos->castling = (uint8_t)rights;

    /* 4. En-passant target. */
    const char *epf = fields[3];
    if (strcmp(epf, "-") == 0) {
        pos->ep = (int8_t)NO_SQUARE;
    } else {
        if (strlen(epf) != 2 || epf[0] < 'a' || epf[0] > 'h' ||
            epf[1] < '1' || epf[1] > '8') {
            return fen_fail(err, errsz, "invalid en passant square");
        }
        int ef = epf[0] - 'a';
        int er = epf[1] - '1';
        if (pos->side == WHITE) {
            /* Black just moved: target square is on rank 6, black pawn on rank 5. */
            if (er != 5) {
                return fen_fail(err, errsz, "en passant square has wrong rank for side to move");
            }
            int pawn_sq = make_square(ef, 4);
            if (pos->board[pawn_sq] != BP) {
                return fen_fail(err, errsz, "en passant square has no double-pushed black pawn");
            }
            int target = make_square(ef, 5);
            if (pos->board[target] != EMPTY) {
                return fen_fail(err, errsz, "en passant target square is occupied");
            }
            pos->ep = (int8_t)target;
        } else {
            /* White just moved: target square is on rank 3, white pawn on rank 4. */
            if (er != 2) {
                return fen_fail(err, errsz, "en passant square has wrong rank for side to move");
            }
            int pawn_sq = make_square(ef, 3);
            if (pos->board[pawn_sq] != WP) {
                return fen_fail(err, errsz, "en passant square has no double-pushed white pawn");
            }
            int target = make_square(ef, 2);
            if (pos->board[target] != EMPTY) {
                return fen_fail(err, errsz, "en passant target square is occupied");
            }
            pos->ep = (int8_t)target;
        }
    }

    /* 5/6. Clocks. */
    long long halfmove = 0;
    long long fullmove = 1;
    if (nfields >= 5) {
        if (!parse_uint_field(fields[4], 0, 1000000, &halfmove)) {
            return fen_fail(err, errsz, "invalid halfmove clock");
        }
    }
    if (nfields >= 6) {
        if (!parse_uint_field(fields[5], 1, 10000000, &fullmove)) {
            return fen_fail(err, errsz, "invalid fullmove number");
        }
    }
    pos->halfmove = (int)halfmove;
    pos->fullmove = (int)fullmove;

    /* Build bitboards and locate kings. */
    for (int sq = 0; sq < 64; sq++) {
        int piece = pos->board[sq];
        if (piece == EMPTY) {
            continue;
        }
        pos->bb[piece] |= bit(sq);
        pos->color_bb[piece_color(piece)] |= bit(sq);
        pos->occupied |= bit(sq);
        if (piece_type(piece) == KING) {
            pos->king_sq[piece_color(piece)] = (uint8_t)sq;
        }
    }

    /* Position legality checks that need attack tables. */
    if (king_attacks[pos->king_sq[WHITE]] & bit(pos->king_sq[BLACK])) {
        return fen_fail(err, errsz, "kings are adjacent");
    }
    /* The player who just moved must not have left their own king in check. */
    if (is_square_attacked(pos, pos->king_sq[pos->side ^ 1], pos->side)) {
        return fen_fail(err, errsz, "side not to move is in check");
    }

    pos->ply = 0;
    pos->key = compute_key(pos);
    pos->history[0] = pos->key;
    return true;
}

static void buf_putc(char *buf, size_t bufsize, size_t *len, char c) {
    if (*len + 1 < bufsize) {
        buf[(*len)++] = c;
    }
}

static void buf_puts(char *buf, size_t bufsize, size_t *len, const char *s) {
    while (*s) {
        buf_putc(buf, bufsize, len, *s++);
    }
}

void fen_generate(const Position *pos, char *buf, size_t bufsize) {
    if (!buf || bufsize == 0) {
        return;
    }
    size_t len = 0;
    for (int rank = 7; rank >= 0; rank--) {
        int empty = 0;
        for (int file = 0; file < 8; file++) {
            int piece = pos->board[rank * 8 + file];
            if (piece == EMPTY) {
                empty++;
            } else {
                if (empty > 0) {
                    buf_putc(buf, bufsize, &len, (char)('0' + empty));
                    empty = 0;
                }
                buf_putc(buf, bufsize, &len, piece_to_char(piece));
            }
        }
        if (empty > 0) {
            buf_putc(buf, bufsize, &len, (char)('0' + empty));
        }
        if (rank > 0) {
            buf_putc(buf, bufsize, &len, '/');
        }
    }
    buf_putc(buf, bufsize, &len, ' ');
    buf_putc(buf, bufsize, &len, pos->side == WHITE ? 'w' : 'b');
    buf_putc(buf, bufsize, &len, ' ');
    if (pos->castling == 0) {
        buf_putc(buf, bufsize, &len, '-');
    } else {
        if (pos->castling & CASTLE_WK) buf_putc(buf, bufsize, &len, 'K');
        if (pos->castling & CASTLE_WQ) buf_putc(buf, bufsize, &len, 'Q');
        if (pos->castling & CASTLE_BK) buf_putc(buf, bufsize, &len, 'k');
        if (pos->castling & CASTLE_BQ) buf_putc(buf, bufsize, &len, 'q');
    }
    buf_putc(buf, bufsize, &len, ' ');
    if (pos->ep == NO_SQUARE) {
        buf_putc(buf, bufsize, &len, '-');
    } else {
        buf_putc(buf, bufsize, &len, (char)('a' + file_of(pos->ep)));
        buf_putc(buf, bufsize, &len, (char)('1' + rank_of(pos->ep)));
    }
    buf_putc(buf, bufsize, &len, ' ');
    char clocks[64];
    snprintf(clocks, sizeof(clocks), "%d %d", pos->halfmove, pos->fullmove);
    buf_puts(buf, bufsize, &len, clocks);
    buf[len] = '\0';
}

bool is_square_attacked(const Position *pos, int sq, int by_color) {
    uint64_t occ = pos->occupied;
    /* A pawn of by_color attacks sq if it stands on a square from which an
     * opponent pawn would attack sq, hence the by_color ^ 1 table lookup. */
    if (pawn_attacks[by_color ^ 1][sq] & pos->bb[make_piece(by_color, PAWN)]) {
        return true;
    }
    if (knight_attacks[sq] & pos->bb[make_piece(by_color, KNIGHT)]) {
        return true;
    }
    if (king_attacks[sq] & pos->bb[make_piece(by_color, KING)]) {
        return true;
    }
    uint64_t diagonal = pos->bb[make_piece(by_color, BISHOP)] |
                        pos->bb[make_piece(by_color, QUEEN)];
    if (bishop_attacks(sq, occ) & diagonal) {
        return true;
    }
    uint64_t straight = pos->bb[make_piece(by_color, ROOK)] |
                        pos->bb[make_piece(by_color, QUEEN)];
    if (rook_attacks(sq, occ) & straight) {
        return true;
    }
    return false;
}

bool in_check(const Position *pos, int color) {
    return is_square_attacked(pos, pos->king_sq[color], color ^ 1);
}

void make_move(Position *pos, Move m) {
    int from = move_from(m);
    int to = move_to(m);
    int kind = move_kind(m);
    int side = pos->side;
    int opp = side ^ 1;

    Undo *u = &pos->undo[pos->ply];
    u->key = pos->key;
    u->move = m;
    u->castling = pos->castling;
    u->ep = pos->ep;
    u->halfmove = pos->halfmove;

    int moved = pos->board[from];
    u->moved = (uint8_t)moved;

    uint64_t k = pos->key;
    if (pos->ep != NO_SQUARE) {
        k ^= zob_ep[file_of(pos->ep)];
    }
    k ^= zob_castling[pos->castling];

    int captured = EMPTY;
    int cap_sq = -1;
    if (kind == MK_EP) {
        cap_sq = to + (side == WHITE ? -8 : 8);
        captured = pos->board[cap_sq];
    } else if (pos->board[to] != EMPTY) {
        cap_sq = to;
        captured = pos->board[to];
    }
    u->captured = (uint8_t)captured;

    if (captured != EMPTY) {
        pos->board[cap_sq] = EMPTY;
        pos->bb[captured] &= ~bit(cap_sq);
        pos->color_bb[opp] &= ~bit(cap_sq);
        pos->occupied &= ~bit(cap_sq);
        k ^= zob_piece[captured][cap_sq];
    }

    /* Lift the moving piece from its origin. */
    pos->board[from] = EMPTY;
    pos->bb[moved] &= ~bit(from);
    pos->color_bb[side] &= ~bit(from);
    pos->occupied &= ~bit(from);
    k ^= zob_piece[moved][from];

    if (kind >= MK_PROMO_N) {
        int promo = make_piece(side, move_promo_type(m));
        pos->board[to] = (uint8_t)promo;
        pos->bb[promo] |= bit(to);
        pos->color_bb[side] |= bit(to);
        pos->occupied |= bit(to);
        k ^= zob_piece[promo][to];
    } else if (kind == MK_CASTLE) {
        pos->board[to] = (uint8_t)moved;
        pos->bb[moved] |= bit(to);
        pos->color_bb[side] |= bit(to);
        pos->occupied |= bit(to);
        k ^= zob_piece[moved][to];

        int rank_base = to & 56;
        int rook_from, rook_to;
        if ((to & 7) == 6) {          /* king to g-file: short castle */
            rook_from = rank_base + 7;
            rook_to = rank_base + 5;
        } else {                      /* king to c-file: long castle */
            rook_from = rank_base;
            rook_to = rank_base + 3;
        }
        int rook = pos->board[rook_from];
        pos->board[rook_from] = EMPTY;
        pos->bb[rook] &= ~bit(rook_from);
        pos->color_bb[side] &= ~bit(rook_from);
        pos->occupied &= ~bit(rook_from);
        k ^= zob_piece[rook][rook_from];

        pos->board[rook_to] = (uint8_t)rook;
        pos->bb[rook] |= bit(rook_to);
        pos->color_bb[side] |= bit(rook_to);
        pos->occupied |= bit(rook_to);
        k ^= zob_piece[rook][rook_to];
        pos->king_sq[side] = (uint8_t)to;
    } else {
        pos->board[to] = (uint8_t)moved;
        pos->bb[moved] |= bit(to);
        pos->color_bb[side] |= bit(to);
        pos->occupied |= bit(to);
        k ^= zob_piece[moved][to];
        if (piece_type(moved) == KING) {
            pos->king_sq[side] = (uint8_t)to;
        }
    }

    int rights = castling_rights_after(pos->castling, from);
    rights = castling_rights_after(rights, to);
    pos->castling = (uint8_t)rights;
    k ^= zob_castling[rights];

    int ep = NO_SQUARE;
    if (kind == MK_DOUBLE) {
        ep = (from + to) / 2;
    }
    pos->ep = (int8_t)ep;
    if (ep != NO_SQUARE) {
        k ^= zob_ep[file_of(ep)];
    }

    if (piece_type(moved) == PAWN || captured != EMPTY) {
        pos->halfmove = 0;
    } else {
        pos->halfmove++;
    }
    if (side == BLACK) {
        pos->fullmove++;
    }
    pos->side = (uint8_t)opp;
    k ^= zob_side;
    pos->key = k;
    pos->ply++;
    pos->history[pos->ply] = k;
}

void unmake_move(Position *pos, Move m) {
    (void)m; /* the undo stack is authoritative; m is kept for call symmetry */
    pos->ply--;
    Undo *u = &pos->undo[pos->ply];
    Move um = u->move;
    int from = move_from(um);
    int to = move_to(um);
    int kind = move_kind(um);
    int mover = pos->side ^ 1; /* side restoring its turn */
    int opp = pos->side;
    int moved = u->moved;
    int captured = u->captured;

    /* Remove whatever now sits on the destination (moved or promoted piece). */
    int at_to = pos->board[to];
    pos->board[to] = EMPTY;
    pos->bb[at_to] &= ~bit(to);
    pos->color_bb[mover] &= ~bit(to);
    pos->occupied &= ~bit(to);

    if (captured != EMPTY) {
        int cap_sq = (kind == MK_EP) ? (to + (mover == WHITE ? -8 : 8)) : to;
        pos->board[cap_sq] = (uint8_t)captured;
        pos->bb[captured] |= bit(cap_sq);
        pos->color_bb[opp] |= bit(cap_sq);
        pos->occupied |= bit(cap_sq);
    }

    pos->board[from] = (uint8_t)moved;
    pos->bb[moved] |= bit(from);
    pos->color_bb[mover] |= bit(from);
    pos->occupied |= bit(from);

    if (kind == MK_CASTLE) {
        int rank_base = to & 56;
        int rook_from, rook_to;
        if ((to & 7) == 6) {
            rook_from = rank_base + 7;
            rook_to = rank_base + 5;
        } else {
            rook_from = rank_base;
            rook_to = rank_base + 3;
        }
        int rook = pos->board[rook_to];
        pos->board[rook_to] = EMPTY;
        pos->bb[rook] &= ~bit(rook_to);
        pos->color_bb[mover] &= ~bit(rook_to);
        pos->occupied &= ~bit(rook_to);

        pos->board[rook_from] = (uint8_t)rook;
        pos->bb[rook] |= bit(rook_from);
        pos->color_bb[mover] |= bit(rook_from);
        pos->occupied |= bit(rook_from);
        pos->king_sq[mover] = (uint8_t)from;
    } else if (piece_type(moved) == KING) {
        pos->king_sq[mover] = (uint8_t)from;
    }

    pos->side = (uint8_t)mover;
    pos->castling = u->castling;
    pos->ep = u->ep;
    pos->halfmove = u->halfmove;
    if (mover == BLACK) {
        pos->fullmove--;
    }
    pos->key = u->key;
}

void make_null_move(Position *pos) {
    Undo *u = &pos->undo[pos->ply];
    u->key = pos->key;
    u->move = MOVE_NONE;
    u->moved = EMPTY;
    u->captured = EMPTY;
    u->castling = pos->castling;
    u->ep = pos->ep;
    u->halfmove = pos->halfmove;

    uint64_t k = pos->key;
    if (pos->ep != NO_SQUARE) {
        k ^= zob_ep[file_of(pos->ep)];
    }
    pos->ep = (int8_t)NO_SQUARE;
    pos->side ^= 1;
    k ^= zob_side;
    pos->halfmove++;
    pos->key = k;
    pos->ply++;
    pos->history[pos->ply] = k;
}

void unmake_null_move(Position *pos) {
    pos->ply--;
    Undo *u = &pos->undo[pos->ply];
    pos->side ^= 1;
    pos->ep = u->ep;
    pos->halfmove = u->halfmove;
    pos->key = u->key;
}

int position_repetition_count(const Position *pos) {
    int count = 1;
    int max_back = pos->halfmove;
    if (max_back > pos->ply) {
        max_back = pos->ply;
    }
    /* Only positions with the same side to move can repeat: step by 2. */
    for (int back = 2; back <= max_back; back += 2) {
        if (pos->history[pos->ply - back] == pos->key) {
            count++;
        }
    }
    return count;
}

bool position_is_repetition(const Position *pos) {
    return position_repetition_count(pos) >= 2;
}

bool position_is_threefold(const Position *pos) {
    return position_repetition_count(pos) >= 3;
}

bool is_insufficient_material(const Position *pos) {
    /* Any pawn, rook or queen on the board means mate is still possible. */
    if ((pos->color_bb[WHITE] | pos->color_bb[BLACK]) &
        (pos->bb[WP] | pos->bb[BP] | pos->bb[WR] | pos->bb[BR] |
         pos->bb[WQ] | pos->bb[BQ])) {
        return false;
    }
    int wb = popcount64(pos->bb[WB]);
    int wn = popcount64(pos->bb[WN]);
    int bb = popcount64(pos->bb[BB]);
    int bn = popcount64(pos->bb[BN]);
    int minors = wb + wn + bb + bn;
    if (minors <= 1) {
        return true; /* K vs K, K+minor vs K */
    }
    /* King and bishop against king and bishop on same-colored squares. */
    if (minors == 2 && wb == 1 && bb == 1 && wn == 0 && bn == 0) {
        int wsq = lsb_index(pos->bb[WB]);
        int bsq = lsb_index(pos->bb[BB]);
        if (((file_of(wsq) + rank_of(wsq)) & 1) ==
            ((file_of(bsq) + rank_of(bsq)) & 1)) {
            return true;
        }
    }
    return false;
}
