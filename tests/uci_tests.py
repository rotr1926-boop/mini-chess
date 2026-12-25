#!/usr/bin/env python3
"""UCI integration tests for mini-chess (Python standard library only).

Runs the engine binary through stdin/stdout, checks protocol behavior under a
concurrent search thread (isready/stop/quit while searching), validates moves
with the independent rules implementation in tests/chess_ref.py, and plays a
short self-play game.
"""

import os
import queue
import re
import subprocess
import sys
import threading
import time
import traceback

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path.insert(0, HERE)

from chess_ref import Board, START_FEN  # noqa: E402

BIN = os.environ.get("MINI_CHESS_BIN")
if not BIN:
    BIN = os.path.join(REPO, "mini-chess")
if not os.path.isabs(BIN) and not os.path.exists(BIN):
    BIN = os.path.join(REPO, BIN)

INFO_RE = re.compile(
    r"^info depth (\d+) seldepth (\d+) score (cp|mate) (-?\d+) "
    r"nodes (\d+) nps (\d+) time (\d+)(?: pv (.+))?$"
)


class EngineError(Exception):
    pass


class Engine:
    def __init__(self):
        self.proc = subprocess.Popen(
            [BIN],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
        )
        self.q = queue.Queue()
        self.reader = threading.Thread(target=self._read_loop, daemon=True)
        self.reader.start()
        self.closed = False

    def _read_loop(self):
        try:
            for line in self.proc.stdout:
                self.q.put(line.rstrip("\r\n"))
        finally:
            self.q.put(None)

    def send(self, cmd):
        if self.closed or self.proc.poll() is not None:
            raise EngineError("engine is not running")
        self.proc.stdin.write(cmd + "\n")
        self.proc.stdin.flush()

    def read_line(self, timeout=10.0):
        try:
            line = self.q.get(timeout=timeout)
        except queue.Empty:
            raise TimeoutError("timed out waiting for engine output")
        if line is None:
            code = self.proc.poll()
            if code is None:
                try:
                    code = self.proc.wait(timeout=1.0)
                except subprocess.TimeoutExpired:
                    pass
            raise EngineError("engine closed stdout (exit code %r)" % (code,))
        return line

    def collect_until(self, predicate, timeout=10.0):
        """Read lines until predicate(line) is true; returns (lines, match)."""
        deadline = time.monotonic() + timeout
        lines = []
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("timed out waiting for matching line; got %r" % (lines[-5:],))
            line = self.read_line(timeout=remaining)
            lines.append(line)
            if predicate(line):
                return lines, line

    def read_until(self, prefix, timeout=10.0):
        lines, _ = self.collect_until(lambda l: l.startswith(prefix), timeout)
        return lines

    def wait_ready(self, timeout=10.0):
        self.send("isready")
        lines = self.read_until("readyok", timeout)
        return lines

    def wait_bestmove(self, timeout=15.0):
        lines, best = self.collect_until(lambda l: l.startswith("bestmove "), timeout)
        parts = best.split()
        if len(parts) < 2:
            raise EngineError("malformed bestmove line: %r" % best)
        return lines, parts[1]

    def quit(self, timeout=10.0):
        if self.closed:
            return self.proc.returncode
        self.closed = True
        try:
            if self.proc.poll() is None:
                self.proc.stdin.write("quit\n")
                self.proc.stdin.flush()
        except (BrokenPipeError, OSError):
            pass
        try:
            self.proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait(timeout=2.0)
            raise EngineError("engine did not exit after quit")
        try:
            self.proc.stdin.close()
        except OSError:
            pass
        self.reader.join(timeout=1.0)
        return self.proc.returncode

    def kill(self):
        if self.closed:
            return
        self.closed = True
        try:
            if self.proc.poll() is None:
                self.proc.kill()
        except OSError:
            pass
        try:
            self.proc.wait(timeout=2.0)
        except Exception:
            pass


class Session:
    def __init__(self):
        self.engine = None

    def __enter__(self):
        self.engine = Engine()
        return self.engine

    def __exit__(self, exc_type, exc, tb):
        try:
            code = self.engine.quit(timeout=5.0)
            if exc_type is None and code != 0:
                raise EngineError("engine exited with code %r" % (code,))
        except Exception:
            self.engine.kill()
            if exc_type is None:
                raise


def handshake(e):
    e.send("uci")
    lines = e.read_until("uciok", timeout=10.0)
    if len(lines) < 2:
        raise AssertionError("short uci handshake: %r" % lines)
    joined = "\n".join(lines)
    for needle in (
        "id name mini-chess",
        "id author rotr1926-boop",
        "option name Hash type spin default 64 min 1 max 4096",
        "option name Clear Hash type button",
        "uciok",
    ):
        if needle not in joined:
            raise AssertionError("handshake missing %r in %r" % (needle, lines))
    for line in e.wait_ready():
        pass


def info_fields(line):
    m = INFO_RE.match(line)
    if not m:
        raise AssertionError("malformed info line: %r" % line)
    return {
        "depth": int(m.group(1)),
        "seldepth": int(m.group(2)),
        "score_kind": m.group(3),
        "score_value": int(m.group(4)),
        "nodes": int(m.group(5)),
        "nps": int(m.group(6)),
        "time": int(m.group(7)),
        "pv": m.group(8).split() if m.group(8) else [],
    }


def validate_pv(fen, pv):
    board = Board.from_fen(fen)
    for mv in pv:
        if mv not in board.legal_moves():
            raise AssertionError("illegal PV move %r in %r" % (mv, pv))
        board = board.push(mv)
    return board


def check_bestmove_in_position(fen, best):
    board = Board.from_fen(fen)
    legal = set(board.legal_moves())
    if best == "0000":
        if legal:
            raise AssertionError("engine returned 0000 but %d legal moves exist" % len(legal))
        return
    if best not in legal:
        raise AssertionError("illegal bestmove %r from %s" % (best, fen))


# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------

def test_handshake_and_idle_commands():
    with Session() as e:
        handshake(e)
        e.send("")
        e.send("   ")
        e.send("this_is_not_a_uci_command 1 2 3")
        e.send("debug on")
        e.wait_ready()
        # No bestmove should be emitted while idle.
        try:
            extra = e.read_line(timeout=0.15)
            raise AssertionError("unexpected output while idle: %r" % extra)
        except TimeoutError:
            pass


def test_options_and_case_insensitivity():
    with Session() as e:
        handshake(e)
        e.send("setoption name Hash value 8")
        e.wait_ready()
        e.send("setoption name hAsH value 4")
        e.wait_ready()
        e.send("setoption name Clear Hash")
        e.wait_ready()
        e.send("setoption name clear hash")
        e.wait_ready()
        e.send("setoption name Unknown option value 123")
        e.wait_ready()

        bad_values = ["0", "-5", "4097", "abc", "12 34", ""]
        for value in bad_values:
            e.send(("setoption name Hash value %s" % value).strip())
            lines = e.wait_ready()
            joined = "\n".join(lines)
            if "invalid Hash" not in joined:
                raise AssertionError("missing invalid Hash message for %r: %r" % (value, lines))
            # Engine is still responsive and can search.
        e.send("setoption name Hash value 16")
        e.wait_ready()
        e.send("ucinewgame")
        e.wait_ready()
        e.send("position startpos")
        e.send("go depth 2")
        _, best = e.wait_bestmove()
        check_bestmove_in_position(START_FEN, best)


def test_position_startpos_moves_display_and_illegal_move():
    moves = ["e2e4", "e7e5", "g1f3", "b8c6", "f1b5"]
    board = Board.from_fen(START_FEN)
    for mv in moves:
        board = board.push(mv)
    expected_fen = board.fen()

    with Session() as e:
        handshake(e)
        e.send("position startpos moves " + " ".join(moves))
        e.send("d")
        lines, fen_line = e.collect_until(lambda l: l.startswith("FEN: "))
        if fen_line[len("FEN: "):] != expected_fen:
            raise AssertionError("display FEN mismatch: %r vs %r" % (fen_line, expected_fen))
        if not any("a b c d e f g h" in l for l in lines):
            raise AssertionError("display did not print board labels")

        # Illegal move in the list: valid prefix is kept, error is reported.
        prefix = ["e2e4", "e7e5"]
        bprefix = Board.from_fen(START_FEN)
        for mv in prefix:
            bprefix = bprefix.push(mv)
        e.send("position startpos moves " + " ".join(prefix + ["e2e4", "g1f3"]))
        lines, err = e.collect_until(lambda l: "illegal move" in l)
        if "e2e4" not in err:
            raise AssertionError("illegal move message lacks move: %r" % err)
        e.wait_ready()
        e.send("d")
        _, fen_line2 = e.collect_until(lambda l: l.startswith("FEN: "))
        if fen_line2[len("FEN: "):] != bprefix.fen():
            raise AssertionError("position after illegal move prefix mismatch: %r" % fen_line2)
        e.send("go depth 1")
        _, best = e.wait_bestmove()
        check_bestmove_in_position(bprefix.fen(), best)


def test_position_fen_variants_and_perft_command():
    cases = [
        ("r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1", [], 2, 2039),
        ("8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1", [], 3, 2812),
        ("4k3/8/8/3pP3/8/8/8/4K3 w - d6 0 1", ["e5d6"], 1, None),
        ("r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1", ["e1g1"], 1, None),
        ("3k4/3p4/8/K1P4r/8/8/8/8 b - - 0 1", ["d7d5"], 2, None),
        ("3k4/3p4/8/K1P4r/8/8/8/8 b - - 0 1", [], 3, 1670),
        ("4k3/8/8/8/8/8/6q1/R3K2R w KQ - 0 1", [], 3, 9513),
    ]
    with Session() as e:
        handshake(e)
        for fen, moves, perft_depth, expected in cases:
            cmd = "position fen " + fen
            if moves:
                cmd += " moves " + " ".join(moves)
            e.send(cmd)
            board = Board.from_fen(fen)
            for mv in moves:
                board = board.push(mv)
            e.send("d")
            _, fen_line = e.collect_until(lambda l: l.startswith("FEN: "))
            if fen_line[len("FEN: "):] != board.fen():
                raise AssertionError("FEN roundtrip mismatch: %r vs %r" %
                                     (fen_line, board.fen()))
            if expected is not None:
                e.send("perft %d" % perft_depth)
                lines, pline = e.collect_until(lambda l: l.startswith("perft depth "))
                m = re.match(r"^perft depth (\d+) nodes (\d+) time (\d+) ms nps (\d+)$", pline)
                if not m:
                    raise AssertionError("malformed perft line: %r" % pline)
                if int(m.group(1)) != perft_depth or int(m.group(2)) != expected:
                    raise AssertionError("perft mismatch: %r expected %d depth %d" %
                                         (pline, expected, perft_depth))
                if int(m.group(3)) < 0 or int(m.group(4)) < 0:
                    raise AssertionError("negative perft timing: %r" % pline)

        # Invalid FEN must be rejected with an info string and no crash;
        # the previously loaded position remains active.
        e.send("position fen r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1")
        e.send("position fen not/a/valid fen w - - 0 1")
        lines, err = e.collect_until(lambda l: "invalid FEN" in l)
        e.wait_ready()
        e.send("d")
        _, fen_line = e.collect_until(lambda l: l.startswith("FEN: "))
        if fen_line[len("FEN: "):] != "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1":
            raise AssertionError("invalid FEN clobbered current position: %r" % fen_line)


def test_go_depth_info_pv_and_mates():
    with Session() as e:
        handshake(e)
        e.send("position startpos")
        e.send("go depth 3")
        lines, best = e.wait_bestmove()
        infos = [info_fields(l) for l in lines if l.startswith("info depth ")]
        if not infos:
            raise AssertionError("no info lines for go depth 3")
        depths = [i["depth"] for i in infos]
        if depths != sorted(depths) or depths[-1] != 3:
            raise AssertionError("unexpected info depths: %r" % depths)
        for info in infos:
            if info["score_kind"] not in ("cp", "mate"):
                raise AssertionError("bad score kind")
            if info["nodes"] <= 0 or info["nps"] < 0 or info["time"] < 0:
                raise AssertionError("bad counters in %r" % info)
            if not info["pv"]:
                raise AssertionError("missing pv in %r" % info)
        validate_pv(START_FEN, infos[-1]["pv"])
        check_bestmove_in_position(START_FEN, best)

        # Mate in 1: score mate 1 (positive for side to move) and Ra8#.
        mate1 = "6k1/5ppp/8/8/8/8/5PPP/R5K1 w - - 0 1"
        e.send("position fen " + mate1)
        e.send("go depth 4")
        lines, best = e.wait_bestmove()
        infos = [info_fields(l) for l in lines if l.startswith("info depth ") and " pv " in l]
        if not infos:
            raise AssertionError("no info line for mate in 1")
        last = infos[-1]
        if (last["score_kind"], last["score_value"]) != ("mate", 1):
            raise AssertionError("expected score mate 1, got %r" % (last,))
        if best != "a1a8":
            raise AssertionError("expected bestmove a1a8, got %r" % best)
        validate_pv(mate1, last["pv"])

        # Checkmate and stalemate roots: bestmove 0000.
        for fen, kind, value in (
            ("7k/6Q1/6K1/8/8/8/8/8 b - - 0 1", "mate", 0),
            ("7k/5Q2/6K1/8/8/8/8/8 b - - 0 1", "cp", 0),
        ):
            e.send("position fen " + fen)
            e.send("go depth 3")
            lines, best = e.wait_bestmove()
            infos = [info_fields(l) for l in lines if l.startswith("info depth ")]
            if not infos:
                raise AssertionError("no info line for terminal position")
            if (infos[-1]["score_kind"], infos[-1]["score_value"]) != (kind, value):
                raise AssertionError("terminal score mismatch: %r" % infos[-1])
            if best != "0000":
                raise AssertionError("terminal position should return 0000, got %r" % best)


def test_go_limits_movetime_nodes_clocks():
    with Session() as e:
        handshake(e)
        e.send("position startpos")

        # movetime: should return promptly around the requested time.
        t0 = time.monotonic()
        e.send("go movetime 150")
        lines, best = e.wait_bestmove(timeout=5.0)
        elapsed = time.monotonic() - t0
        check_bestmove_in_position(START_FEN, best)
        if elapsed > 1.5:
            raise AssertionError("movetime 150 took %.3fs" % elapsed)
        infos = [info_fields(l) for l in lines if l.startswith("info depth ")]
        if infos and infos[-1]["time"] > 1000:
            raise AssertionError("reported time too large: %r" % infos[-1])

        # nodes limit: never exceed the budget in info lines.
        e.send("go nodes 5000")
        lines, best = e.wait_bestmove(timeout=5.0)
        check_bestmove_in_position(START_FEN, best)
        infos = [info_fields(l) for l in lines if l.startswith("info depth ")]
        for info in infos:
            if info["nodes"] > 5000:
                raise AssertionError("nodes limit exceeded: %r" % info)

        # Clocks: with 200ms left the engine must answer promptly.
        t0 = time.monotonic()
        e.send("go wtime 200 btime 200 winc 0 binc 0")
        lines, best = e.wait_bestmove(timeout=5.0)
        elapsed = time.monotonic() - t0
        check_bestmove_in_position(START_FEN, best)
        if elapsed > 1.5:
            raise AssertionError("clock search took %.3fs" % elapsed)

        # Clock and movestogo limits: with 1s left and 20 moves to go the
        # engine must answer promptly.
        t0 = time.monotonic()
        e.send("go wtime 1000 btime 1000 winc 10 binc 10 movestogo 20")
        lines, best = e.wait_bestmove(timeout=5.0)
        elapsed = time.monotonic() - t0
        check_bestmove_in_position(START_FEN, best)
        if elapsed > 3.0:
            raise AssertionError("clock search took %.3fs" % elapsed)

        # Depth limit from black side too.
        e.send("position startpos moves e2e4")
        e.send("go depth 2")
        lines, best = e.wait_bestmove(timeout=5.0)
        infos = [info_fields(l) for l in lines if l.startswith("info depth ")]
        if not infos or max(i["depth"] for i in infos) > 2:
            raise AssertionError("depth limit not respected: %r" % infos)
        check_bestmove_in_position(Board.from_fen(START_FEN).push("e2e4").fen(), best)


def test_infinite_isready_and_stop():
    with Session() as e:
        handshake(e)
        e.send("position startpos")
        e.send("go infinite")
        # Wait for at least one info line, proving the worker is searching.
        e.collect_until(lambda l: l.startswith("info depth "), timeout=10.0)

        # isready must be answered while the infinite search keeps running.
        t0 = time.monotonic()
        e.send("isready")
        lines = e.read_until("readyok", timeout=3.0)
        ready_elapsed = time.monotonic() - t0
        if any(l.startswith("bestmove ") for l in lines):
            raise AssertionError("infinite search ended before stop: %r" % lines)
        if ready_elapsed > 2.0:
            raise AssertionError("readyok during search took %.3fs" % ready_elapsed)

        # stop must interrupt promptly and print a legal bestmove.
        t0 = time.monotonic()
        e.send("stop")
        lines, best = e.wait_bestmove(timeout=5.0)
        stop_elapsed = time.monotonic() - t0
        if stop_elapsed > 2.0:
            raise AssertionError("stop took %.3fs" % stop_elapsed)
        check_bestmove_in_position(START_FEN, best)

        # stop without a running search is harmless.
        e.send("stop")
        e.wait_ready()
        # Engine is reusable after stop.
        e.send("position startpos moves e2e4")
        e.send("go depth 1")
        _, best2 = e.wait_bestmove(timeout=5.0)
        check_bestmove_in_position(Board.from_fen(START_FEN).push("e2e4").fen(), best2)

        # Stopping immediately after starting an infinite search still yields
        # exactly one legal bestmove and leaves the engine responsive.
        e.send("position startpos")
        e.send("go infinite")
        e.send("stop")
        lines, best3 = e.wait_bestmove(timeout=5.0)
        check_bestmove_in_position(START_FEN, best3)
        if sum(1 for l in lines if l.startswith("bestmove ")) != 1:
            raise AssertionError("duplicate bestmove on immediate stop")
        e.wait_ready()


def test_quit_during_search_prints_bestmove_and_exits():
    e = Engine()
    try:
        handshake(e)
        e.send("position startpos")
        e.send("go infinite")
        e.collect_until(lambda l: l.startswith("info depth "), timeout=10.0)
        e.send("quit")
        t0 = time.monotonic()
        e.closed = True
        remaining = []
        deadline = time.monotonic() + 3.0
        while True:
            left = deadline - time.monotonic()
            if left <= 0:
                raise AssertionError("engine did not exit promptly on quit")
            try:
                line = e.read_line(timeout=left)
            except EngineError:
                break
            remaining.append(line)
        code = e.proc.wait(timeout=3.0)
        if code != 0:
            raise AssertionError("quit during search exited with %r" % code)
        if time.monotonic() - t0 > 2.0:
            raise AssertionError("quit during search was slow")
        best_lines = [l for l in remaining if l.startswith("bestmove ")]
        if len(best_lines) != 1:
            raise AssertionError("expected exactly one bestmove on quit, got %r" % remaining)
        check_bestmove_in_position(START_FEN, best_lines[0].split()[1])
    finally:
        if not e.closed:
            e.kill()
        else:
            try:
                e.proc.wait(timeout=1.0)
            except Exception:
                e.kill()


def test_invalid_commands_tolerated():
    with Session() as e:
        handshake(e)
        # Use a stalemate position so even accidental default-depth searches
        # finish immediately and deterministically.
        stalemate = "7k/5Q2/6K1/8/8/8/8/8 b - - 0 1"
        e.send("position fen " + stalemate)
        for cmd in (
            "go depth abc",
            "go movetime -5",
            "go nodes xyz",
            "go depth 0",
            "setoption",
            "setoption name",
            "perft 99",
            "perft abc",
            "position",
            "position fen",
            "position weird stuff",
            "unknown command with args",
        ):
            e.send(cmd)
            e.wait_ready(timeout=10.0)
        # Consume any bestmoves produced by invalid go parameters.
        time.sleep(0.1)
        # Flush queued lines by asking isready and reading until readyok.
        e.wait_ready()
        e.send("position startpos")
        e.send("go depth 1")
        lines, best = e.wait_bestmove()
        # There may be leftover lines from earlier invalid commands; skip them
        # until the final answer is consumed. The final bestmove must be legal.
        check_bestmove_in_position(START_FEN, best)


def test_bestmove_legality_across_positions():
    positions = [
        "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1",
        "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1",
        "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8",
        "r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10",
        "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1",
        "4k3/8/8/3pP3/8/8/8/4K3 w - d6 0 1",
        "r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1",
        "4k3/P7/8/8/8/8/8/4K3 w - - 0 1",
        "4k3/p6p/8/2q5/4N3/8/P6P/4K3 w - - 0 1",
        "1r4k1/P5pp/8/8/8/8/6PP/6K1 w - - 0 1",
        "2rr3k/pp3pp1/1nnqbN1p/3pN3/2pP4/2P3Q1/PPB4P/R4RK1 w - - 0 1",
    ]
    with Session() as e:
        handshake(e)
        for fen in positions:
            e.send("position fen " + fen)
            e.send("go depth 2")
            lines, best = e.wait_bestmove(timeout=10.0)
            check_bestmove_in_position(fen, best)
            infos = [l for l in lines if l.startswith("info depth ")]
            if not infos:
                raise AssertionError("no info for %s" % fen)


def test_self_play_game():
    with Session() as e:
        handshake(e)
        board = Board.from_fen(START_FEN)
        history = []
        key_counts = {board.position_key(): 1}
        termination = None
        max_plies = 200
        for ply in range(max_plies):
            legal = board.legal_moves()
            if not legal:
                termination = "checkmate" if board.in_check(board.side) else "stalemate"
                break
            if board.halfmove >= 100:
                termination = "fifty-move"
                break
            if key_counts.get(board.position_key(), 0) >= 3:
                termination = "threefold"
                break
            cmd = "position startpos"
            if history:
                cmd += " moves " + " ".join(history)
            e.send(cmd)
            e.send("go depth 1")
            lines, best = e.wait_bestmove(timeout=15.0)
            if best == "0000":
                raise AssertionError("engine returned 0000 with legal moves at ply %d" % ply)
            if best not in legal:
                raise AssertionError("illegal self-play move %r at ply %d" % (best, ply))
            board = board.push(best)
            history.append(best)
            key = board.position_key()
            key_counts[key] = key_counts.get(key, 0) + 1
        else:
            raise AssertionError("self-play did not terminate in %d plies: %s" %
                                 (max_plies, " ".join(history)))
        if termination is None:
            raise AssertionError("self-play ended without termination reason")
        if not history:
            raise AssertionError("self-play made no moves")
        # Position after the game is accepted and engine still responds.
        e.send("position startpos moves " + " ".join(history))
        e.send("d")
        _, fen_line = e.collect_until(lambda l: l.startswith("FEN: "))
        if fen_line[len("FEN: "):] != board.fen():
            raise AssertionError("final self-play FEN mismatch: %r vs %r" %
                                 (fen_line, board.fen()))
        e.wait_ready()
        e.send("ucinewgame")
        e.wait_ready()


def test_uci_promotion_notation():
    fen = "1r4k1/P5pp/8/8/8/8/6PP/6K1 w - - 0 1"
    with Session() as e:
        handshake(e)
        e.send("position fen " + fen)
        e.send("go depth 4")
        lines, best = e.wait_bestmove()
        if best != "a7b8q":
            raise AssertionError("expected promotion a7b8q, got %r" % best)
        check_bestmove_in_position(fen, best)
        infos = [info_fields(l) for l in lines if l.startswith("info depth ")]
        validate_pv(fen, infos[-1]["pv"])


def test_independent_reference_perft_crosscheck():
    # Compare the engine's perft against the literal Python rules model on
    # positions covering castling, en passant (including the rank-pin case)
    # and promotions.
    cases = [
        ("r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1", 2),
        ("3k4/3p4/8/K1P4r/8/8/8/8 b - - 0 1", 3),
        ("4k3/8/8/3pP3/8/8/8/4K3 w - d6 0 1", 3),
        ("4k3/P7/8/8/8/8/8/4K3 w - - 0 1", 3),
        ("4k3/8/8/8/8/8/6q1/R3K2R w KQ - 0 1", 3),
        ("r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1", 2),
    ]
    with Session() as e:
        handshake(e)
        for fen, depth in cases:
            expected = Board.from_fen(fen).perft(depth)
            e.send("position fen " + fen)
            e.send("perft %d" % depth)
            lines, pline = e.collect_until(lambda l: l.startswith("perft depth "))
            m = re.match(r"^perft depth (\d+) nodes (\d+) time (\d+) ms nps (\d+)$", pline)
            if not m or int(m.group(2)) != expected:
                raise AssertionError("reference perft mismatch for %s depth %d: %r vs %d" %
                                     (fen, depth, pline, expected))


TESTS = [
    test_handshake_and_idle_commands,
    test_options_and_case_insensitivity,
    test_position_startpos_moves_display_and_illegal_move,
    test_position_fen_variants_and_perft_command,
    test_go_depth_info_pv_and_mates,
    test_go_limits_movetime_nodes_clocks,
    test_infinite_isready_and_stop,
    test_quit_during_search_prints_bestmove_and_exits,
    test_invalid_commands_tolerated,
    test_bestmove_legality_across_positions,
    test_self_play_game,
    test_uci_promotion_notation,
    test_independent_reference_perft_crosscheck,
]


def main():
    passed = 0
    failed = 0
    for test in TESTS:
        name = test.__name__
        t0 = time.monotonic()
        try:
            test()
        except Exception:
            failed += 1
            print("FAIL %s (%.2fs)" % (name, time.monotonic() - t0))
            traceback.print_exc()
        else:
            passed += 1
            print("PASS %s (%.2fs)" % (name, time.monotonic() - t0))
    print("uci tests: %d passed, %d failed (binary %s)" % (passed, failed, BIN))
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
