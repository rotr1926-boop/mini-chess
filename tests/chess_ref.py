"""Small independent chess rules implementation used by the integration tests.

It is intentionally simple and literal (mailbox board, scanning attacks, ray
walking) so that it shares no move-generation code with the C engine.  It is
used to validate UCI bestmoves, drive short self-play games and cross-check
some tricky perft positions at low depth.
"""

WHITE = "w"
BLACK = "b"

START_FEN = "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"

KNIGHT_DELTAS = ((1, 2), (2, 1), (2, -1), (1, -2), (-1, -2), (-2, -1), (-2, 1), (-1, 2))
KING_DELTAS = ((1, 0), (1, 1), (0, 1), (-1, 1), (-1, 0), (-1, -1), (0, -1), (1, -1))
BISHOP_DIRS = ((1, 1), (1, -1), (-1, 1), (-1, -1))
ROOK_DIRS = ((1, 0), (-1, 0), (0, 1), (0, -1))
QUEEN_DIRS = BISHOP_DIRS + ROOK_DIRS


def sq_name(sq):
    return chr(ord("a") + (sq & 7)) + str((sq >> 3) + 1)


def parse_sq(name):
    return (int(name[1]) - 1) * 8 + (ord(name[0]) - ord("a"))


def is_white(piece):
    return piece.isupper()


def color_of(piece):
    return WHITE if piece.isupper() else BLACK


class Board:
    def __init__(self, board, side, castling, ep, halfmove, fullmove):
        self.board = board          # list of 64 chars, '.' for empty
        self.side = side            # 'w' or 'b'
        self.castling = castling    # subset string in KQkq order
        self.ep = ep                # square index or None
        self.halfmove = halfmove
        self.fullmove = fullmove

    @classmethod
    def from_fen(cls, fen):
        fields = fen.split()
        if len(fields) < 4:
            raise ValueError("FEN needs at least 4 fields")
        board = ["."] * 64
        rows = fields[0].split("/")
        if len(rows) != 8:
            raise ValueError("FEN needs 8 ranks")
        for row_i, row in enumerate(rows):
            r = 7 - row_i
            f = 0
            for c in row:
                if c.isdigit():
                    f += int(c)
                else:
                    if f >= 8:
                        raise ValueError("rank overflow")
                    board[r * 8 + f] = c
                    f += 1
            if f != 8:
                raise ValueError("rank does not sum to 8")
        side = fields[1]
        if side not in ("w", "b"):
            raise ValueError("bad side")
        castling = "" if fields[2] == "-" else fields[2]
        ep = None if fields[3] == "-" else parse_sq(fields[3])
        halfmove = int(fields[4]) if len(fields) > 4 else 0
        fullmove = int(fields[5]) if len(fields) > 5 else 1
        return cls(board, side, castling, ep, halfmove, fullmove)

    def copy(self):
        return Board(list(self.board), self.side, self.castling, self.ep,
                     self.halfmove, self.fullmove)

    def piece_at(self, f, r):
        if 0 <= f < 8 and 0 <= r < 8:
            return self.board[r * 8 + f]
        return None

    def find_king(self, color):
        target = "K" if color == WHITE else "k"
        for sq, p in enumerate(self.board):
            if p == target:
                return sq
        raise ValueError("king not found")

    def is_attacked(self, sq, by_color):
        """True if sq is attacked by any piece of by_color."""
        sf, sr = sq & 7, sq >> 3
        for p_sq, piece in enumerate(self.board):
            if piece == "." or color_of(piece) != by_color:
                continue
            pf, pr = p_sq & 7, p_sq >> 3
            df, dr = sf - pf, sr - pr
            kind = piece.upper()
            if kind == "P":
                step = 1 if by_color == WHITE else -1
                if dr == step and abs(df) == 1:
                    return True
            elif kind == "N":
                if (abs(df), abs(dr)) in ((1, 2), (2, 1)):
                    return True
            elif kind == "K":
                if max(abs(df), abs(dr)) == 1:
                    return True
            elif kind in ("B", "R", "Q"):
                if kind in ("B", "Q") and abs(df) == abs(dr) and df != 0:
                    step_f = 1 if df > 0 else -1
                    step_r = 1 if dr > 0 else -1
                    f, r = pf + step_f, pr + step_r
                    blocked = False
                    while (f, r) != (sf, sr):
                        if self.board[r * 8 + f] != ".":
                            blocked = True
                            break
                        f += step_f
                        r += step_r
                    if not blocked:
                        return True
                if kind in ("R", "Q") and (df == 0 or dr == 0) and (df != 0 or dr != 0):
                    step_f = (df > 0) - (df < 0)
                    step_r = (dr > 0) - (dr < 0)
                    f, r = pf + step_f, pr + step_r
                    blocked = False
                    while (f, r) != (sf, sr):
                        if self.board[r * 8 + f] != ".":
                            blocked = True
                            break
                        f += step_f
                        r += step_r
                    if not blocked:
                        return True
        return False

    def in_check(self, color):
        return self.is_attacked(self.find_king(color), BLACK if color == WHITE else WHITE)

    def _pseudo_moves(self):
        moves = []
        side = self.side
        own_upper = side == WHITE
        for sq in range(64):
            piece = self.board[sq]
            if piece == "." or is_white(piece) != own_upper:
                continue
            f, r = sq & 7, sq >> 3
            kind = piece.upper()
            if kind == "P":
                dr = 1 if side == WHITE else -1
                start_rank = 1 if side == WHITE else 6
                promo_rank = 7 if side == WHITE else 0
                nr = r + dr
                if 0 <= nr < 8:
                    to = nr * 8 + f
                    if self.board[to] == ".":
                        if nr == promo_rank:
                            for pr in ("n", "b", "r", "q"):
                                moves.append((sq, to, pr))
                        else:
                            moves.append((sq, to, ""))
                            if r == start_rank:
                                to2 = (r + 2 * dr) * 8 + f
                                if self.board[to2] == ".":
                                    moves.append((sq, to2, ""))
                    for df in (-1, 1):
                        nf = f + df
                        if 0 <= nf < 8:
                            cto = nr * 8 + nf
                            target = self.board[cto]
                            if target != "." and is_white(target) != own_upper:
                                if nr == promo_rank:
                                    for pr in ("n", "b", "r", "q"):
                                        moves.append((sq, cto, pr))
                                else:
                                    moves.append((sq, cto, ""))
                            elif self.ep is not None and cto == self.ep and target == ".":
                                cap_sq = cto - (8 if side == WHITE else -8)
                                cap = self.board[cap_sq]
                                if cap != "." and is_white(cap) != own_upper and cap.upper() == "P":
                                    moves.append((sq, cto, ""))
            elif kind == "N":
                for df, dr2 in KNIGHT_DELTAS:
                    nf, nr = f + df, r + dr2
                    if 0 <= nf < 8 and 0 <= nr < 8:
                        to = nr * 8 + nf
                        target = self.board[to]
                        if target == "." or is_white(target) != own_upper:
                            moves.append((sq, to, ""))
            elif kind == "K":
                for df, dr2 in KING_DELTAS:
                    nf, nr = f + df, r + dr2
                    if 0 <= nf < 8 and 0 <= nr < 8:
                        to = nr * 8 + nf
                        target = self.board[to]
                        if target == "." or is_white(target) != own_upper:
                            moves.append((sq, to, ""))
            else:
                dirs = BISHOP_DIRS if kind == "B" else ROOK_DIRS if kind == "R" else QUEEN_DIRS
                for df, dr2 in dirs:
                    nf, nr = f + df, r + dr2
                    while 0 <= nf < 8 and 0 <= nr < 8:
                        to = nr * 8 + nf
                        target = self.board[to]
                        if target == ".":
                            moves.append((sq, to, ""))
                        else:
                            if is_white(target) != own_upper:
                                moves.append((sq, to, ""))
                            break
                        nf += df
                        nr += dr2
        # Castling.
        if side == WHITE:
            if "K" in self.castling and self.board[4] == "K" and self.board[7] == "R" \
                    and self.board[5] == "." and self.board[6] == "." \
                    and not self.is_attacked(4, BLACK) and not self.is_attacked(5, BLACK) \
                    and not self.is_attacked(6, BLACK):
                moves.append((4, 6, ""))
            if "Q" in self.castling and self.board[4] == "K" and self.board[0] == "R" \
                    and self.board[1] == "." and self.board[2] == "." and self.board[3] == "." \
                    and not self.is_attacked(4, BLACK) and not self.is_attacked(3, BLACK) \
                    and not self.is_attacked(2, BLACK):
                moves.append((4, 2, ""))
        else:
            if "k" in self.castling and self.board[60] == "k" and self.board[63] == "r" \
                    and self.board[61] == "." and self.board[62] == "." \
                    and not self.is_attacked(60, WHITE) and not self.is_attacked(61, WHITE) \
                    and not self.is_attacked(62, WHITE):
                moves.append((60, 62, ""))
            if "q" in self.castling and self.board[60] == "k" and self.board[56] == "r" \
                    and self.board[57] == "." and self.board[58] == "." and self.board[59] == "." \
                    and not self.is_attacked(60, WHITE) and not self.is_attacked(59, WHITE) \
                    and not self.is_attacked(58, WHITE):
                moves.append((60, 58, ""))
        return moves

    @staticmethod
    def _move_to_uci(mv):
        frm, to, promo = mv
        return sq_name(frm) + sq_name(to) + promo

    def _make(self, mv):
        frm, to, promo = mv
        b = list(self.board)
        side = self.side
        white = side == WHITE
        ff, fr = frm & 7, frm >> 3
        tf, tr = to & 7, to >> 3
        piece = b[frm]
        mover_kind = piece.upper()
        halfmove = self.halfmove
        fullmove = self.fullmove
        castling = self.castling
        ep = None
        captured = b[to] != "." or (mover_kind == "P" and tf != ff and b[to] == ".")

        if mover_kind == "K" and abs(tf - ff) == 2:
            # Castling: move king and rook.
            b[frm] = "."
            b[to] = piece
            rank = fr
            if tf == 6:
                rook_from, rook_to = rank * 8 + 7, rank * 8 + 5
            else:
                rook_from, rook_to = rank * 8 + 0, rank * 8 + 3
            rook = b[rook_from]
            b[rook_from] = "."
            b[rook_to] = rook
        elif mover_kind == "P" and self.ep is not None and to == self.ep and tf != ff and b[to] == ".":
            # En passant: remove the pawn behind the target square.
            cap_sq = to - (8 if white else -8)
            b[cap_sq] = "."
            b[frm] = "."
            b[to] = piece
        else:
            b[frm] = "."
            if mover_kind == "P" and tr == (7 if white else 0):
                b[to] = promo.upper() if white else promo.lower()
            else:
                b[to] = piece
            if mover_kind == "P" and abs(to - frm) == 16:
                ep = (frm + to) // 2

        if mover_kind == "P" or captured:
            halfmove = 0
        else:
            halfmove += 1
        if not white:
            fullmove += 1

        # Castling rights change when a king or rook leaves, or a rook is taken
        # on its home square.
        rights = set(castling)
        for sq in (frm, to):
            if sq == 4:
                rights.discard("K")
                rights.discard("Q")
            elif sq == 7:
                rights.discard("K")
            elif sq == 0:
                rights.discard("Q")
            elif sq == 60:
                rights.discard("k")
                rights.discard("q")
            elif sq == 63:
                rights.discard("k")
            elif sq == 56:
                rights.discard("q")
        new_castling = "".join(c for c in "KQkq" if c in rights)
        return Board(b, BLACK if white else WHITE, new_castling, ep, halfmove, fullmove)

    def legal_moves(self):
        own_color = self.side
        result = []
        for mv in self._pseudo_moves():
            child = self._make(mv)
            if not child.is_attacked(child.find_king(own_color), child.side):
                result.append(self._move_to_uci(mv))
        return result

    def push(self, uci):
        if not isinstance(uci, str) or len(uci) not in (4, 5):
            raise ValueError("bad move string")
        frm = parse_sq(uci[0:2])
        to = parse_sq(uci[2:4])
        promo = uci[4].lower() if len(uci) == 5 else ""
        for mv in self._pseudo_moves():
            if mv == (frm, to, promo):
                child = self._make(mv)
                if child.is_attacked(child.find_king(self.side), child.side):
                    raise ValueError("illegal move %s" % uci)
                return child
        raise ValueError("illegal move %s" % uci)

    def fen(self):
        rows = []
        for r in range(7, -1, -1):
            empty = 0
            s = []
            for f in range(8):
                p = self.board[r * 8 + f]
                if p == ".":
                    empty += 1
                else:
                    if empty:
                        s.append(str(empty))
                        empty = 0
                    s.append(p)
            if empty:
                s.append(str(empty))
            rows.append("".join(s))
        castling = self.castling if self.castling else "-"
        ep = "-" if self.ep is None else sq_name(self.ep)
        return "%s %s %s %s %d %d" % ("/".join(rows), self.side, castling, ep,
                                      self.halfmove, self.fullmove)

    def position_key(self):
        """Key for repetition detection in tests (board/side/rights/ep)."""
        return (tuple(self.board), self.side, self.castling, self.ep)

    def perft(self, depth):
        if depth == 0:
            return 1
        own_color = self.side
        total = 0
        for mv in self._pseudo_moves():
            child = self._make(mv)
            if child.is_attacked(child.find_king(own_color), child.side):
                continue
            total += 1 if depth == 1 else child.perft(depth - 1)
        return total
