#!/usr/bin/env python3
"""Reproducible search benchmark and tactics suite for mini-chess.

Usage:
    python3 tools/benchmark.py                 # default fixed-depth + tactics
    python3 tools/benchmark.py --tactics-only

All numbers are measured live from the engine binary; nothing is hardcoded
from earlier runs.  Moves are validated with tests/chess_ref.py.
"""

import os
import queue
import re
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(REPO, "tests"))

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

BENCH_POSITIONS = [
    ("startpos", START_FEN, 8),
    ("kiwipete",
     "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1", 8),
    ("position5",
     "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8", 8),
    ("position6",
     "r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10", 8),
    ("quiet_middlegame",
     "r1bq1rk1/pp2bppp/2n1pn2/3p4/3P4/2NBPN2/PP3PPP/R1BQ1RK1 w - - 0 8", 8),
]

# name, FEN, accepted bestmoves, note.  Expected moves were verified by hand
# and, for the mating positions, with an independent brute-force shallow mate
# search using tests/chess_ref.py.
TACTICS = [
    ("back_rank_mate_1",
     "6k1/5ppp/8/8/8/8/5PPP/R5K1 w - - 0 1",
     ("a1a8",),
     "Ra8 checkmate"),
    ("kqk_mate_2",
     "8/8/8/8/8/3K4/3Q4/k7 w - - 0 1",
     ("d3c3", "d3c2"),
     "K+Q vs K mate in 2 (two winning moves)"),
    ("kqk_mate_3",
     "3Q4/6k1/8/7K/8/8/8/8 w - - 0 1",
     ("d8e7",),
     "K+Q vs K mate in 3 (unique first move)"),
    ("queen_sac_mate_2",
     "2rr3k/pp3pp1/1nnqbN1p/3pN3/2pP4/2P3Q1/PPB4P/R4RK1 w - - 0 1",
     ("g3g6",),
     "public Win at Chess style combination, mate in 2"),
    ("hanging_queen",
     "4k3/p6p/8/2q5/4N3/8/P6P/4K3 w - - 0 1",
     ("e4c5",),
     "Nxc5 wins the queen"),
    ("knight_fork",
     "r3k3/6pp/8/1N6/8/8/PP4PP/4K3 w - - 0 1",
     ("b5c7",),
     "Nc7+ forks king and rook"),
    ("promotion_capture",
     "1r4k1/P5pp/8/8/8/8/6PP/6K1 w - - 0 1",
     ("a7b8q",),
     "axb8=Q wins the rook and promotes"),
]


class Engine:
    def __init__(self):
        self.proc = subprocess.Popen(
            [BIN], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, text=True, bufsize=1)
        self.q = queue.Queue()
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()

    def _read(self):
        for line in self.proc.stdout:
            self.q.put(line.rstrip("\r\n"))
        self.q.put(None)

    def send(self, cmd):
        self.proc.stdin.write(cmd + "\n")
        self.proc.stdin.flush()

    def read_line(self, timeout=120.0):
        line = self.q.get(timeout=timeout)
        if line is None:
            raise RuntimeError("engine exited unexpectedly")
        return line

    def collect_until(self, prefix, timeout=120.0):
        deadline = time.monotonic() + timeout
        lines = []
        while True:
            left = deadline - time.monotonic()
            if left <= 0:
                raise TimeoutError("timeout waiting for %r" % prefix)
            line = self.read_line(left)
            lines.append(line)
            if line.startswith(prefix):
                return lines

    def quit(self):
        try:
            self.send("quit")
            self.proc.wait(timeout=5.0)
        except Exception:
            self.proc.kill()
            self.proc.wait(timeout=2.0)


def parse_infos(lines):
    out = []
    for line in lines:
        m = INFO_RE.match(line)
        if m:
            out.append({
                "depth": int(m.group(1)),
                "seldepth": int(m.group(2)),
                "score_kind": m.group(3),
                "score_value": int(m.group(4)),
                "nodes": int(m.group(5)),
                "nps": int(m.group(6)),
                "time": int(m.group(7)),
                "pv": m.group(8).split() if m.group(8) else [],
            })
    return out


def format_score(info):
    return "%s %d" % (info["score_kind"], info["score_value"])


def valid_bestmove(fen, best, pv):
    board = Board.from_fen(fen)
    legal = set(board.legal_moves())
    if best == "0000":
        return not legal
    if best not in legal:
        return False
    for mv in pv:
        if mv not in board.legal_moves():
            return False
        board = board.push(mv)
    return True


def setup_engine(e):
    e.send("uci")
    e.collect_until("uciok", timeout=10.0)
    e.send("setoption name Hash value 64")
    e.send("isready")
    e.collect_until("readyok", timeout=10.0)


def run_fixed_depth(e, fen, depth):
    e.send("ucinewgame")
    e.send("isready")
    e.collect_until("readyok", timeout=10.0)
    e.send("position fen " + fen)
    t0 = time.perf_counter()
    e.send("go depth %d" % depth)
    lines = e.collect_until("bestmove ", timeout=180.0)
    wall_ms = (time.perf_counter() - t0) * 1000.0
    infos = parse_infos(lines)
    best = lines[-1].split()[1]
    if not infos:
        raise RuntimeError("no info line")
    return infos[-1], best, wall_ms


def run_timed(e, fen, movetime_ms):
    e.send("ucinewgame")
    e.send("isready")
    e.collect_until("readyok", timeout=10.0)
    e.send("position fen " + fen)
    t0 = time.perf_counter()
    e.send("go movetime %d" % movetime_ms)
    lines = e.collect_until("bestmove ", timeout=180.0)
    wall_ms = (time.perf_counter() - t0) * 1000.0
    infos = parse_infos(lines)
    best = lines[-1].split()[1]
    return infos[-1] if infos else None, best, wall_ms


def main():
    tactics_only = "--tactics-only" in sys.argv
    e = Engine()
    failed = False
    try:
        setup_engine(e)
        if not tactics_only:
            print("== fixed-depth search benchmark ==")
            total_nodes = 0
            total_time = 0.0
            for name, fen, depth in BENCH_POSITIONS:
                info, best, wall = run_fixed_depth(e, fen, depth)
                if not valid_bestmove(fen, best, info["pv"]):
                    print("INVALID bestmove/PV for", name)
                    failed = True
                t_ms = max(info["time"], 1)
                nps = info["nodes"] * 1000.0 / t_ms
                total_nodes += info["nodes"]
                total_time += t_ms
                print("%-18s depth %d seldepth %-2d nodes %-9d time %5d ms "
                      "nps %-9.0f wall %7.1f ms score %-8s best %s" %
                      (name, info["depth"], info["seldepth"], info["nodes"],
                       info["time"], nps, wall, format_score(info), best))
            if total_time > 0:
                print("aggregate over %d positions: nodes %d, engine time %.0f ms, "
                      "weighted nps %.0f" %
                      (len(BENCH_POSITIONS), total_nodes, total_time,
                       total_nodes * 1000.0 / total_time))

            print("== time-limited benchmark (go movetime 2000) ==")
            for name, fen, _ in BENCH_POSITIONS[:3]:
                info, best, wall = run_timed(e, fen, 2000)
                if info is None:
                    print("no completed iteration for", name, "wall", wall)
                    continue
                if not valid_bestmove(fen, best, info["pv"]):
                    print("INVALID bestmove/PV for", name)
                    failed = True
                t_ms = max(info["time"], 1)
                print("%-18s depth %d nodes %-9d time %5d ms nps %-9.0f "
                      "wall %7.1f ms score %-8s best %s" %
                      (name, info["depth"], info["nodes"], info["time"],
                       info["nodes"] * 1000.0 / t_ms, wall,
                       format_score(info), best))

        print("== tactics suite (go depth 6) ==")
        solved = 0
        total = 0
        for name, fen, expected, note in TACTICS:
            total += 1
            info, best, wall = run_fixed_depth(e, fen, 6)
            ok = best in expected and valid_bestmove(fen, best, info["pv"])
            if ok:
                solved += 1
            print("%s %-20s best %-6s expected %-14s depth %d nodes %-7d "
                  "time %4d ms score %-8s (%s)" %
                  ("SOLVED" if ok else "MISSED", name, best,
                   "/".join(expected), info["depth"], info["nodes"],
                   info["time"], format_score(info), note))
            if not ok:
                failed = True
        print("tactics: %d/%d solved" % (solved, total))
    finally:
        e.quit()
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
