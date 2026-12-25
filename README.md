# mini-chess

A complete, from-scratch UCI chess engine in C11, built around bitboards, magic-bitboard attack tables, Zobrist hashing, a transposition table, iterative-deepening alpha-beta search with quiescence and modern pruning, and a hand-crafted tapered evaluation. It has no external dependencies beyond libc and pthreads, and no opening book or tablebases: every move it plays comes from its own search.

The project is meant to be readable as well as fast: the rules, hashing, search, evaluation, transposition table and protocol layers are separate, commented modules under `src/`. An independent Python rules implementation in `tests/chess_ref.py` validates protocol moves, self-play games, tricky perft positions and the tactics benchmark results.

## Features

- **Full legal chess rules**: sliding/leaping pieces, castling (both sides, rights updates, cannot castle out of/through/into check), en passant (immediate only, with discovered-check legality handled by make/check/unmake), underpromotion and promotion captures, checkmate, stalemate, fifty-move rule, repetition tracking, and insufficient-material detection.
- **Board and hashing**: 64-bit bitboards in little-endian rank-file order, deterministic splitmix64 Zobrist keys (piece/square, castling mask, en-passant file, side), fast `make_move`/`unmake_move` with a 16-byte undo record, and a null-move helper. Incremental keys are verified against from-scratch recomputation in tests.
- **FEN**: strict board/material/castling/en-passant/clock validation with descriptive error messages, 4/5/6-field input accepted, canonical 6-field output, and round-trip tests. Invalid FENs are rejected without touching the previously loaded position in the UCI loop.
- **Move generation**: precomputed leaper tables and magic-bitboard sliders generated offline by `tools/gen_magics.c`; pseudo-legal generation plus uniform legality filtering, with castling transit/destination safety checked during generation. `perft` is built in.
- **Evaluation**: material plus tapered midgame/endgame piece-square tables, bishop pair, doubled/isolated/passed pawns, rook bonuses on open/semi-open files, a middlegame pawn-shield king-safety term, and a small side-to-move tempo bonus. Game phase is computed from remaining non-pawn material.
- **Search**: iterative-deepening fail-soft negamax alpha-beta with principal variation search (PVS), triangular PV table, transposition-table cutoffs and move ordering, quiescence search (captures, promotions, check evasions, stand-pat, delta pruning), MVV-LVA/promotion/killer/history ordering, guarded null-move pruning, capped check extensions, non-PV late move reductions, and draw scoring.
- **Transposition table**: 16-byte entries with full 64-bit key verification, depth, bound flag (`EXACT`/`LOWER`/`UPPER`), best move and generation-based aging; mate scores are stored relative to the root and converted on probe. Size is configurable from 1 to 4096 MiB; cleared on `ucinewgame` and `Clear Hash`.
- **Time management and protocol**: UCI loop with a separate search pthread, atomic stop flag, serialized output, working `isready`/`stop`/`quit` during long searches, `go` limits (`depth`, `nodes`, `movetime`, `wtime`/`btime`, `winc`/`binc`, `movestogo`, `infinite`), debug commands `d` and `perft N`.
- **Tests**: C unit suite, perft suite (standard and deep known values plus tricky edge positions), independent Python rules model, Python UCI integration suite, ASan+UBSan build target and ThreadSanitizer target. See [Tests](#tests).

## Build

Requirements: a C11 compiler (tested with GCC 16.2.1), `make`, POSIX threads, and Python 3 for the integration/benchmark scripts. The engine uses a few POSIX interfaces (`pthreads`, `clock_gettime`, `getline`, `strtok_r`); it targets Linux/Unix-like systems.

```sh
make                 # builds ./mini-chess from separate objects in build/
make test            # unit tests, standard perft suite, Python UCI tests
make perft           # standalone standard perft suite
make perft-deep      # optional deep perft values (~18 s here, 594M nodes)
make test-san        # all tests under AddressSanitizer + UndefinedBehaviorSanitizer
make test-tsan       # optional ThreadSanitizer run (unit + quick perft + UCI)
make bench           # reproducible search benchmark and tactics suite
make clean
```

The default build flags are `-O2 -g -std=c11 -Wall -Wextra -Wpedantic -pthread` (plus `-D_POSIX_C_SOURCE=200809L`); a clean build produces no warnings.

The fixed magic constants in `src/magics.h` were generated once with the deterministic tool:

```sh
cc -O2 -std=c11 tools/gen_magics.c -o build/gen_magics && build/gen_magics > src/magics.h
```

## UCI usage and example session

Start the engine and speak UCI on stdin/stdout:

```text
$ ./mini-chess
uci
id name mini-chess 1.0
id author rotr1926-boop
option name Hash type spin default 64 min 1 max 4096
option name Clear Hash type button
uciok
isready
readyok
position startpos moves e2e4 e7e5
go depth 4
info depth 1 seldepth 3 score cp 40 nodes 38 nps 38000 time 0 pv b1c3
info depth 2 seldepth 6 score cp 10 nodes 177 nps 88500 time 2 pv b1c3 b8c6
info depth 3 seldepth 6 score cp 40 nodes 1225 nps 306250 time 4 pv b1c3 b8c6 g1f3
info depth 4 seldepth 10 score cp 10 nodes 5064 nps 1012800 time 5 pv b1c3 b8c6 g1f3 g8f6
bestmove b1c3
quit
```

The exact numbers in that sample are from a real local run.

### Supported commands

| Command | Behavior |
| --- | --- |
| `uci` | Prints `id name`, `id author`, the two options and `uciok`. |
| `isready` | Immediately prints `readyok`, even while a search is running. |
| `setoption name Hash value N` | Resizes the transposition table to `N` MiB, `1 <= N <= 4096`; invalid values are ignored with an `info string` error. Case-insensitive name. |
| `setoption name Clear Hash` | Clears the transposition table (button option). |
| `ucinewgame` | Stops any search, resets the game position to startpos and clears the transposition table. |
| `position startpos [moves ...]` | Sets the start position and applies legal UCI moves. |
| `position fen <FEN> [moves ...]` | Parses/validates a FEN (4, 5 or 6 fields) and applies legal UCI moves. |
| `go ...` | Starts a search in a worker thread. Supported parameters: `depth`, `nodes`, `movetime`, `wtime`, `btime`, `winc`, `binc`, `movestogo`, `infinite`; `ponder` is accepted but treated as a normal search, and `mate` is accepted/ignored. A bare `go` searches to depth 6. |
| `stop` | Stops the active search; the worker prints its `bestmove`. Harmless if idle. |
| `quit` | Stops and joins any active search, frees resources and exits with status 0. |
| `d` | Prints an ASCII board, the current FEN and the Zobrist key. |
| `perft N` | Runs perft to depth `N` (0..10) from the current position, printing `perft depth N nodes X time Y ms nps Z`. |

Blank lines and unknown commands are ignored. Commands that mutate position/options or start a new search first stop and join an active search, so each started search emits exactly one `bestmove` line.

### Info and score conventions

During search each completed iteration emits one line:

```text
info depth D seldepth S score cp X nodes N nps P time T pv move1 move2 ...
```

or `score mate M` instead of `score cp X`. Scores are always from the side-to-move's perspective at the root, as UCI requires. Positive mate scores are mates for the side to move; negative mate scores mean the side to move is getting mated. Terminal root positions (checkmate/stalemate) emit an info line at depth 0 without a `pv` and then `bestmove 0000`. `bestmove 0000` is also used whenever the root has no legal move; otherwise `bestmove` is a legal UCI move such as `e2e4` or `e7e8q`.

If a `position fen` FEN is invalid, the engine prints `info string invalid FEN: <reason>` and keeps the previous position. If a move in a `position ... moves` list is illegal, it prints `info string illegal move '<token>'` and keeps the position after the valid prefix of the list.

## Options and limits

- **Hash**: spin option, default 64 MiB, min 1, max 4096. Internally the entry count is rounded down to a power of two of 16-byte entries. Allocation failure leaves the old table in place and reports an `info string` message.
- **Clear Hash**: button option; clears entries synchronously (stopping a running search first).
- Search depth is capped at 64 (`go depth` values above 64 are clamped); internal extension/ply guard is 128 plies. `perft` depth is restricted to 0..10.
- `go movetime M` uses a hard budget of `M * 0.9` (minimum 1 ms) to leave promptness margin. Clock searches allocate roughly `time_left / 30 + 0.75 * increment` for one move, or `time_left / movestogo + 0.75 * increment` when `movestogo` is present, and cap the hard limit to half the remaining clock (`wtime`/`btime` for the side to move; `winc`/`binc`).
- `go infinite` ignores clock/movetime limits and searches until `stop` (or until it finds a forced mate / reaches the depth cap, at which point it stops gracefully and prints `bestmove`).
- `stop` is checked on every search node via an atomic flag; the hard time limit is checked every 1024 nodes and at every root move. Node limits are exact: the engine does not exceed the requested node budget.

## Architecture

```text
src/
  types.h        basic types, square/piece/move encoding
  attacks.c/.h   leaper tables + magic-bitboard slider tables + self-test
  magics.h       fixed deterministic magic constants (generated offline)
  zobrist.c/.h   deterministic Zobrist key tables
  board.c/.h     Position, FEN parse/generate, make/unmake, rules helpers
  movegen.c/.h   pseudo-legal generation, legality filter, perft, UCI moves
  eval.c/.h      tapered evaluation and piece-square tables
  tt.c/.h        transposition table, bounds, mate-score adjustment
  search.c/.h    iterative-deepening search, quiescence, time/node checks
  uci.c/.h       UCI loop, command parsing, worker thread, output lock
  main.c         entry point
tests/
  unit_tests.c   C unit test runner (3425 checks)
  perft_tests.c  standard/quick/deep perft suites
  chess_ref.py   independent literal chess rules model
  uci_tests.py   Python UCI integration tests
tools/
  gen_magics.c   deterministic magic-finder used to produce src/magics.h
  benchmark.py   fixed-depth/time benchmarks and tactics suite
```

### Board representation and rules

Squares are `rank * 8 + file` with a1 = 0 and h8 = 63. Pieces are encoded as `color * 6 + type`, with `EMPTY = 12`. A `Position` stores the mailbox board, twelve piece bitboards, per-color occupancy, total occupancy, side to move, castling-rights mask, en-passant square, king squares, clocks, Zobrist key, a key-history array for repetition detection and an undo stack.

Moves are 16-bit values: 6-bit from, 6-bit to, and a 3-bit kind (quiet, double pawn push, castling, en passant, or promotion to N/B/R/Q). Captures are inferred from the destination square (or the en-passant kind), which keeps the move compact enough for transposition-table storage.

`make_move` updates board, bitboards, king squares, castling rights (cleared when a king or rook moves, or a rook is captured on a home square), en-passant target, halfmove/fullmove clocks, key history and the incremental Zobrist key in one pass. `unmake_move` reverses it and restores the saved state/key; the unit tests check full state restoration against snapshots and verify the incremental key equals `compute_key` after every tested move and null move.

FEN validation checks structure, piece characters, exactly one king per side, pawn counts, total piece counts, promoted-piece plausibility, back-rank pawns, kings not adjacent, side not to move not in check, castling rights consistency with king/rook squares, en-passant target rank/pawn/emptiness, and the numeric clocks. It accepts 4/5/6 fields (defaulting missing clocks to 0 and 1) and regenerates canonical 6-field FENs. Note that an en-passant target recorded after any valid double push is preserved in FEN and hashed, even if no enemy pawn can currently capture it; this is the usual FEN convention.

Repetition uses Zobrist keys stored after every move, scanning back only within the reversible halfmove window and only same-side-to-move positions. `position_repetition_count` returns the exact occurrence count; `position_is_threefold` tests `>= 3`. The search scores a repeated position (`>= 2` occurrences) as a draw, which is the standard zero-window repetition pruning choice. `is_insufficient_material` recognizes K vs K, K+minor vs K, and same-colored bishop endings.

### Attack generation and move generation

Leaper attacks are tiny lookup tables. Sliders use magic bitboards: relevant occupancy masks are computed at start-up, and fixed 64-bit magic multipliers from `src/magics.h` index per-square attack tables filled by enumerating mask subsets. `attacks_selftest()` compares all slider table lookups against direct ray walking on deterministic random occupancies.

Pseudo-legal moves are generated by iterating pawns, knights, sliders and the king over bitboards. Castling is added only when rights, path emptiness, and king start/transit/destination safety all hold. Every other move is filtered uniformly by `make_move` followed by an attack test on the mover's king; this automatically handles absolute pins, en-passant discovered checks, double checks and illegal check evasions. `generate_captures` emits captures, en-passant and all promotions for quiescence search.

### Zobrist hashing and transposition table

Zobrist tables are filled at start-up by splitmix64 from fixed seeds, so keys are deterministic across runs and platforms. The key includes one random value per piece/square, a 16-entry castling-mask table, an 8-entry en-passant file table, and a side-to-move key. The startpos key is `0x29bae6cd81640cef` and is asserted in the unit tests.

The transposition table stores 16-byte `TTEntry` records: a full 64-bit key, 16-bit signed score, 16-bit move, 8-bit depth, 8-bit bound flag, generation and padding. Probes compare the full key before trusting an entry. Replacement prefers deeper entries within the current generation, and entries from older generations are replaced first; the generation counter ages entries and wraps safely with a full clear after 255 searches. Mate scores are converted by `store += ply` / `probe -= ply` for winning mates and the opposite sign for losing mates, so table entries remain valid when reached at a different ply. The table is lock-free because search is single-threaded; all resizing/clearing happens only after any worker thread has been joined.

### Search

`search.c` runs iterative deepening from depth 1 up to the requested limit (max 64). At each iteration the root iterates the legal moves in the order left by the previous iteration (best-first), using PVS: the first root move gets a full window, later moves get a null window and are re-searched with a full window when they raise alpha.

Internal negamax is fail-soft with triangular PV storage:

- Draw checks run before move generation (with checkmate taking precedence over fifty-move/repetition claims). Nodes that are draw by the fifty-move rule, repetition or insufficient material return 0 and are not stored in the TT.
- Transposition-table probes happen after the check extension; a TT entry with sufficient depth can return an exact score or a bound cutoff. The TT move is always used for ordering when present.
- Null-move pruning is restricted to non-PV nodes, not in check, depth >= 4, with non-pawn material value >= 500 for the side to move (so pawn endgames and lone-minor endgames are not pruned), non-mate window bounds, and static eval >= beta. `R = 2 + (depth >= 7)`. It returns `beta` on success and does not store a TT entry from that shortcut.
- Check extensions add one ply at in-check nodes, capped by a per-iteration extension ply limit so perpetual check lines are controlled by repetition detection and the cap.
- Late move reductions apply only to quiet, non-castling, late (`legal_count > 4`), non-PV moves at depth >= 3 when not in check; reductions grow with move count and depth and are bounded to keep at least one remaining ply, with zero-window re-search and full-window re-search when appropriate.
- Move ordering: TT move, captures/promotions by MVV-LVA (plus promotion value), two killers per ply, then history values indexed by side/from/to. Quiet cutoffs update killers and history.
- Terminal nodes store checkmate scores (`-MATE + ply`) or stalemate scores (0) with an exact bound.

Quiescence search handles in-check nodes by generating and searching all legal evasions (returning checkmate when none exist and checking draw/checkmate precedence); otherwise it uses a stand-pat cutoff, generates captures and all promotions, orders them cheaply, and applies delta pruning to clearly insufficient non-promotion captures while avoiding pruning in mate-score windows. It does not store TT entries.

Mate scores use `MATE = 32000`, `INF = 33000`; the root stops the iteration loop after finding a positive forced mate (`score >= MATE - MAX_PLY`). Info scores convert to `score mate N` using the side-to-move convention.

### Evaluation

`evaluate()` returns centipawns from the side-to-move perspective. It sums material and a custom midgame/endgame piece-square table for each piece (black uses the vertically mirrored square), then adds:

- bishop pair (+30 mg / +45 eg);
- doubled pawns, isolated pawns and passed-pawn rank bonuses (precomputed passed-pawn masks);
- rook bonuses on open/semi-open files;
- a middlegame pawn-shield term around each king (plus penalties for missing shield pawns);
- +10 tempo for the side to move.

Midgame and endgame scores are tapered using phase `min(24, knights + bishops + 2*rooks + 4*queens)` across both sides. Mobility is not included in this version; it is listed in the roadmap.

### Time management and threading

The UCI loop runs on the main thread and owns stdin, the game `Position`, and option changes. Every `go` allocates a search job containing a private copy of the position and limits, resets the atomic stop flag, and creates one worker pthread. The worker runs `search_start`, emits info lines through a mutex-protected output callback, prints exactly one `bestmove` line, and exits.

While the worker searches, the main thread continues reading commands:

- `isready` is answered immediately with `readyok` (lines are serialized by the output mutex, so no partial-line interleaving).
- `stop` stores `true` into the atomic stop flag and joins the worker. The worker checks that flag on every node, aborts mid-search, discards the partial iteration, and prints the best move from the last completed iteration (or the first legal fallback move if none completed).
- `quit`, `ucinewgame`, `position`, `perft`, `setoption Hash`/`Clear Hash`, and a new `go` first stop and join any live worker (emitting its pending `bestmove`) before mutating shared state or starting another search.
- `d` only reads the game position, which the worker never mutates.

The search itself is single-threaded. Time checks are clock_gettime-based: the hard deadline is checked every 1024 nodes and at every root move; the soft deadline is checked between completed iterations. Node counts and stop flags are checked per node. Unit and integration tests exercise stop-before-first-depth, node budgets, time budgets, immediate stop, `isready` during `go infinite`, and `quit` during search. ThreadSanitizer reports no data races.

## Perft results

All expected values below were confirmed on this machine. The standard suite is part of `make test`; the deep suite is optional (`make perft-deep`) and not run by CI. Timings are from one real run on the development machine (Intel Core i7-10700KF, 16 logical CPUs, GCC 16.2.1, `-O2`); another run can differ by tens of percent due to frequency scaling and cache state.

Standard suite (`make perft`): **31/31 passed, 16,590,421 nodes in 480 ms (~34.6M NPS)**.

| Position (short name) | Depth | Nodes | Time |
| --- | ---: | ---: | ---: |
| startpos | 1 / 2 / 3 / 4 / 5 | 20 / 400 / 8,902 / 197,281 / 4,865,609 | 0 / 0 / 0 / 5 / 142 ms |
| Kiwipete | 1 / 2 / 3 / 4 | 48 / 2,039 / 97,862 / 4,085,603 | 0 / 0 / 3 / 116 ms |
| pos3 `8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8` | 1..5 | 14 / 191 / 2,812 / 43,238 / 674,624 | 0 / 0 / 0 / 1 / 22 ms |
| pos4 `r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1` | 1..4 | 6 / 264 / 9,467 / 422,333 | 0 / 0 / 1 / 12 ms |
| pos5 `rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R` | 1..4 | 44 / 1,486 / 62,379 / 2,103,487 | 0 / 0 / 2 / 63 ms |
| pos6 `r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1` | 1..4 | 46 / 2,079 / 89,890 / 3,894,594 | 0 / 0 / 2 / 110 ms |

Extra tricky positions in the standard suite (values at depth 3 cross-checked with the independent Python rules model in `tests/chess_ref.py`):

| Position | Feature | Depth | Nodes |
| --- | --- | ---: | ---: |
| `3k4/3p4/8/K1P4r/8/8/8/8 b - - 0 1` | en-passant capture exposing a rank check is illegal | 3 | 1,670 |
| `r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1` | castling both sides for both colors | 3 | 13,744 |
| `4k3/P7/8/8/8/8/8/4K3 w - - 0 1` | four promotion choices | 3 | 500 |
| `4k3/8/8/3pP3/8/8/8/4K3 w - d6 0 1` | immediate en-passant capture available | 3 | 276 |
| `4k3/8/8/8/8/8/6q1/R3K2R w KQ - 0 1` | castling blocked by attacked transit/destination | 3 | 9,513 |

Deep suite (`make perft-deep`, one measurement): **6/6 passed, 593,631,134 nodes in 17,651 ms (~33.6M NPS)**.

| Position | Depth | Nodes | Time |
| --- | ---: | ---: | ---: |
| startpos | 6 | 119,060,324 | 3,532 ms |
| Kiwipete | 5 | 193,690,690 | 5,654 ms |
| pos3 | 6 | 11,030,083 | 394 ms |
| pos4 | 5 | 15,833,292 | 506 ms |
| pos5 | 5 | 89,941,194 | 2,737 ms |
| pos6 | 5 | 164,075,551 | 4,828 ms |

## Benchmarks and tactics

All numbers below come from `python3 tools/benchmark.py` (`make bench`), which drives the real engine over UCI. Default hash is 64 MiB, one search thread. Fixed-depth searches reset the game between positions; search statistics (`nodes`, `time`, `nps`) are the engine's counters for the last completed iteration, and wall time is measured around the whole command/bestmove round trip.

### Fixed-depth search (`go depth 8`)

| Position | Depth (seldepth) | Nodes | Engine time | NPS | Wall | Score | Best move |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| startpos | 8 (22) | 62,721 | 16 ms | 3,920,062 | 16.8 ms | cp 10 | b1c3 |
| Kiwipete | 8 (31) | 1,251,316 | 435 ms | 2,876,589 | 435.4 ms | cp 12 | d5e6 |
| position5 | 8 (22) | 313,762 | 91 ms | 3,447,934 | 91.6 ms | cp 526 | d7c8r |
| position6 | 8 (27) | 829,887 | 256 ms | 3,241,746 | 256.1 ms | cp 42 | c3d5 |
| quiet middlegame | 8 (27) | 816,845 | 248 ms | 3,293,730 | 248.0 ms | cp 15 | c1d2 |

Aggregate for that run: 3,274,531 nodes over 1,046 ms of engine time, weighted **~3.13M NPS**. Search NPS is lower than perft NPS because of evaluation, move ordering, TT traffic and PVS/LMR re-searches; the numbers above are for an `-O2` single-thread build.

### Time-limited search (`go movetime 2000`)

`movetime 2000` uses a 1800 ms hard budget (10% safety margin; the last partially searched iteration is discarded and not reported in info), which is why wall time is about 1.80 s.

| Position | Last completed depth | Nodes | Engine time | NPS | Wall | Score | Best move |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| startpos | 13 | 3,893,568 | 1,103 ms | 3,529,980 | 1,799.8 ms | cp 16 | e2e4 |
| Kiwipete | 9 | 2,664,537 | 946 ms | 2,816,635 | 1,799.6 ms | cp -45 | d5e6 |
| position5 | 12 | 3,767,179 | 1,054 ms | 3,574,174 | 1,799.3 ms | cp 534 | d7c8r |

### Tactics suite (`go depth 6`)

Expected moves were checked by hand and, for mate positions, with an independent shallow brute-force mate search built on `tests/chess_ref.py`. In `kqk_mate_2` either `d3c3` or `d3c2` forces mate in two; the engine picks `d3c3`. The queen-sacrifice mate-in-two is a public Win at Chess-style position; its winning move `g3g6` was verified as unique for forcing mate in two.

| Tactic | Best move | Expected | Depth | Nodes | Time | Score | Note |
| --- | --- | --- | ---: | ---: | ---: | ---: | --- |
| back_rank_mate_1 | a1a8 | a1a8 | 1 | 24 | 0 ms | mate 1 | Ra8 checkmate |
| kqk_mate_2 | d3c3 | d3c3 / d3c2 | 3 | 1,721 | 0 ms | mate 2 | K+Q vs K mate in 2 |
| kqk_mate_3 | d8e7 | d8e7 | 6 | 36,132 | 6 ms | mate 3 | K+Q vs K mate in 3 (unique first move) |
| queen_sac_mate_2 | g3g6 | g3g6 | 3 | 7,328 | 3 ms | mate 2 | queen-sacrifice mate in 2 |
| hanging_queen | e4c5 | e4c5 | 6 | 5,854 | 2 ms | cp 302 | Nxc5 wins the queen |
| knight_fork | b5c7 | b5c7 | 6 | 11,282 | 3 ms | cp 365 | Nc7+ forks king and rook |
| promotion_capture | a7b8q | a7b8q | 6 | 36,525 | 7 ms | cp 985 | axb8=Q wins the rook and promotes |

Result: **7/7 solved** in the measured run. This is a small sanity suite, not a rating estimate.

## Tests

`make test` runs three layers:

1. **C unit tests** (`tests/unit_tests.c`, 3425 checks in the final run):
   - magic attack self-test and piece attack table checks;
   - FEN round-trips and about 30 invalid-FEN cases with expected error substrings;
   - targeted make/unmake tests for castling (both sides, rights updates and rook captures), en passant (setting/clearing, capture, discovered-check pin), promotion choices and captures, halfmove reset, check evasions, pins and castling safety;
   - random legal games from ten different positions: every pseudo-legal move is made and unmade and checked against a full state snapshot and recomputed Zobrist key (plus random null moves);
   - repetition counts/twofold/threefold, fifty-move resets, insufficient material cases, checkmate/stalemate;
   - transposition table store/probe, bounds, collision safety, generation aging, mate-score adjustment, resize validation/clearing and mate precedence;
   - evaluation symmetry under board/side mirroring, tempo, and material sanity;
   - search tests: mate in 1/2/3, mate on the 100th halfmove, hanging queen, info-line/mate formatting and legal PV parsing, terminal positions, draw scores, depth/node/time limits, pre-set stop flag, plus depth-2 searches from 36 random positions checking bestmove legality and exact position restoration.

2. **Perft suite** (`tests/perft_tests.c`): 31 standard cases (the six standard positions at the required depths plus five tricky edge positions) and an optional six-case deep suite. Default/`make perft` applies the standard suite; `--quick` is used for ThreadSanitizer; `--deep` runs standard + deep. `perft` also verifies that every position is restored exactly after the run.

3. **Python UCI integration tests** (`tests/uci_tests.py`, 13 tests):
   - UCI handshake, idle commands, blank lines and unknown commands;
   - `Hash`/`Clear Hash` options (valid and invalid values, case-insensitive names), `ucinewgame`;
   - `position startpos`/`position fen` with move lists, debug display FEN, illegal move prefix handling, invalid FEN rejection;
   - `perft` totals from the engine and cross-checks against the independent Python model on six positions, including the en-passant rank pin and castling/promotion edges;
   - `go depth` info format, PV legality, mate scores, terminal `bestmove 0000`, promotion notation;
   - `movetime`, `nodes`, clock/`movestogo` responsiveness;
   - `go infinite` with `isready` answered during search, `stop` promptness, immediate `go infinite`/`stop`, reuse after stop;
   - `quit` during search: one bestmove, prompt exit code 0;
   - invalid parameters/commands tolerated;
   - bestmove legality across nine varied positions;
   - a full UCI self-play game at `go depth 1` from startpos until termination, validating every move with the independent model and checking the final FEN.

### Final verification runs on this machine

- `make test`: unit tests **3425 checks / 0 failures**; perft **31/31** (16,590,421 nodes, 480 ms); Python UCI **13/13 passed**.
- `make test-san` (ASan + UBSan, leak detection on): unit **3425 / 0**; standard perft **31/31** (2,155 ms, ~7.7M NPS under sanitizers); Python UCI **13/13 passed**.
- `make test-tsan` (ThreadSanitizer): unit **3425 / 0**; quick perft **20/20**; Python UCI **13/13 passed** (including concurrent `isready`/`stop`/`quit`/self-play scenarios), no races reported.
- Python UCI suite repeated 10 consecutive times on the `-O2` binary: **13/13 passed every run**.
- `make perft-deep`: **6/6** deep values, 593,631,134 nodes in 17,651 ms.
- Clean build with `-Wall -Wextra -Wpedantic`: no warnings.

CI (`.github/workflows/ci.yml`) builds with GCC, runs `make test`, `make perft` and `make test-san`. The deep perft and TSan targets are intentionally optional/local to keep CI time and runner variance modest.

## Limitations and roadmap

Honest scope of the current implementation:

- **Single-threaded search.** The second thread is the UCI command/reader separation, not parallelism; there is no Lazy SMP/thread pool and no UCI `Threads` option.
- **Classical search/eval, no learning.** No NNUE or neural evaluation, no opening book, no endgame tablebases, no MultiPV, no pondering (`ponder` token is ignored), no Chess960 and no `go mate`.
- **Modest pruning/extensions.** Features are deliberately conservative; there is no aspiration window, futility pruning, reverse futility, SEE-based capture pruning/ordering, or mobility term in evaluation. The tactics suite is small and no formal Elo measurement is claimed.
- **Repetition/draw conventions.** The search treats a twofold repetition as a draw and uses the fifty-move count at 100 halfmoves; the public helper can test exact threefold repetition, but UCI play does not adjudicate or announce draws (GUIs do). En-passant files are recorded/hashes after any double push per standard FEN, even without an adjacent capturer.
- **FEN leniency/validation boundaries.** Four/five-field FENs are accepted with defaulted clocks, and castling letters may be given in any order; deeper retrograde legality (e.g., impossible check histories or all promoted-material histories) is not exhaustively proven.
- **Hash and time management.** `Hash` is 1..4096 MiB and is resized/cleared synchronously after joining a search. Time allocation is a simple heuristic, not a trained time manager; `movetime` deliberately uses 90% of the budget and the last aborted iteration is discarded.
- **Platform.** POSIX (pthreads, `clock_gettime`, `getline`, `strtok_r`); not a Windows-native build.

Natural next steps: mobility and king-attack evaluation terms, SEE and better capture pruning, aspiration windows and futility pruning, depth-based history aging, optional opening book, MultiPV, pondering, and eventually multi-threaded search (Lazy SMP).

## License

MIT License. Copyright (c) 2026 rotr1926-boop. See [LICENSE](LICENSE).
