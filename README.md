# mini-chess

A complete, from-scratch UCI chess engine in C11, built around bitboards, magic-bitboard attack tables, Zobrist hashing, a transposition table, iterative-deepening alpha-beta search with quiescence and modern pruning, and a hand-crafted tapered evaluation. The engine core has no external dependencies beyond libc and pthreads, and no opening book or tablebases: every move it plays comes from its own search.

It also ships with **`mini-chess-gui`**, a polished SDL2 graphical board for playing against the engine with the mouse: click a piece to see legal destinations, promote with a picker, undo, flip the board, play as White or Black, follow the engine's depth/eval/nodes/time while it thinks, and read the game in algebraic move history. The GUI links the same rules core as the engine and talks to `./mini-chess` as a real UCI subprocess.

![mini-chess-gui](docs/screenshots/gui.png)

*`mini-chess-gui` after 4. d3: the knight on f3 is selected, showing quiet-move dots and a capture ring on e5; the sidebar shows the engine's search info and move history. Checkmate detection is shown in [docs/screenshots/gui-check.png](docs/screenshots/gui-check.png).*

The project is meant to be readable as well as fast: the rules, hashing, search, evaluation, transposition table, protocol and GUI layers are separate, commented modules under `src/`. An independent Python rules implementation in `tests/chess_ref.py` validates protocol moves, self-play games, tricky perft positions and the tactics benchmark results.

## Features

- **Full legal chess rules**: sliding/leaping pieces, castling (both sides, rights updates, cannot castle out of/through/into check), en passant (immediate only, with discovered-check legality handled by make/check/unmake), underpromotion and promotion captures, checkmate, stalemate, fifty-move rule, repetition tracking, and insufficient-material detection.
- **Board and hashing**: 64-bit bitboards in little-endian rank-file order, deterministic splitmix64 Zobrist keys (piece/square, castling mask, en-passant file, side), fast `make_move`/`unmake_move` with a 16-byte undo record, and a null-move helper. Incremental keys are verified against from-scratch recomputation in tests.
- **FEN**: strict board/material/castling/en-passant/clock validation with descriptive error messages, 4/5/6-field input accepted, canonical 6-field output, and round-trip tests. Invalid FENs are rejected without touching the previously loaded position in the UCI loop.
- **Move generation**: precomputed leaper tables and magic-bitboard sliders generated offline by `tools/gen_magics.c`; pseudo-legal generation plus uniform legality filtering, with castling transit/destination safety checked during generation. `perft` is built in.
- **Evaluation**: material plus tapered midgame/endgame piece-square tables, bishop pair, doubled/isolated/passed pawns, rook bonuses on open/semi-open files, a middlegame pawn-shield king-safety term, and a small side-to-move tempo bonus. Game phase is computed from remaining non-pawn material.
- **Search**: iterative-deepening fail-soft negamax alpha-beta with principal variation search (PVS), triangular PV table, transposition-table cutoffs and move ordering, quiescence search (captures, promotions, check evasions, stand-pat, delta pruning), MVV-LVA/promotion/killer/history ordering, guarded null-move pruning, capped check extensions, non-PV late move reductions, and draw scoring.
- **Transposition table**: 16-byte entries with full 64-bit key verification, depth, bound flag (`EXACT`/`LOWER`/`UPPER`), best move and generation-based aging; mate scores are stored relative to the root and converted on probe. Size is configurable from 1 to 4096 MiB; cleared on `ucinewgame` and `Clear Hash`.
- **Time management and protocol**: UCI loop with a separate search pthread, atomic stop flag, serialized output, working `isready`/`stop`/`quit` during long searches, `go` limits (`depth`, `nodes`, `movetime`, `wtime`/`btime`, `winc`/`binc`, `movestogo`, `infinite`), debug commands `d` and `perft N`.
- **Graphical app (`mini-chess-gui`)**: SDL2 + SDL2_ttf + SDL2_image board with warm cream/terracotta squares, original Staunton-inspired vector piece sprites rasterized to 256×256 transparent PNGs and scaled with linear filtering (12 white/black pieces: king, queen, rook, bishop, knight, pawn), coordinates, last-move/selection/check highlights, legal-move dots and capture rings, and a dark modern sidebar. Mouse-driven selection and promotion picker, New Game / Undo / Flip Board / White / Black / engine-time controls and keyboard shortcuts. Status card (Your move, Check!, Engine thinking…, checkmate/stalemate, fifty-move/threefold/insufficient-material draws), animated engine indicator, depth/score/nodes/time read from UCI `info`, SAN move history with result tag, no duplicated rules code (it links the shared `libchesscore.a`). Engine runs as a non-blocking `fork`+pipe UCI subprocess with handshake timeouts, stale-`bestmove` barriers, bestmove validation against local legal movegen, watchdog timeout, graceful crash/missing-engine messages, and clean reap on exit or SIGTERM. Headless `--screenshot`, `--demo-moves`, `--script-file` and `--smoke` modes support screenshots and automated mouse-flow tests.
- **Tests**: C unit suite, perft suite (standard and deep known values plus tricky edge positions), independent Python rules model, Python UCI integration suite, GUI logic unit tests (993 checks), GUI Xvfb/X11 integration tests (12 tests, including sprite-path/fallback checks), ASan+UBSan build target and ThreadSanitizer target. See [Tests](#tests).

## Build

Requirements: a C11 compiler (tested with GCC 16.2.1), `make`, POSIX threads, and Python 3 for the integration/benchmark scripts. The engine uses a few POSIX interfaces (`pthreads`, `clock_gettime`, `getline`, `strtok_r`); it targets Linux/Unix-like systems.

The optional graphical front end additionally needs SDL2, SDL2_ttf and SDL2_image development packages (`pkg-config` names `sdl2`, `SDL2_ttf` and `SDL2_image`; on Debian/Ubuntu `libsdl2-dev libsdl2-ttf-dev libsdl2-image-dev`, on Arch `sdl2 sdl2_ttf sdl2_image`), a TrueType font for interface text (and fallback chess glyphs) such as DejaVu Sans (`fonts-dejavu-core`), and for headless screenshots/tests `xvfb`, `xdotool` and (optionally, for PNG output) ImageMagick. The original piece sprites are bundled under `assets/pieces/` (SVG sources and 256×256 PNGs); `rsvg-convert` (librsvg) or ImageMagick is only needed to regenerate them with `scripts/make-pieces.sh`. The engine-only build does not need any of these.

```sh
make                 # builds ./mini-chess from separate objects in build/ (engine only, fast)
make gui             # builds ./mini-chess-gui (links build/libchesscore.a + SDL2 + SDL2_ttf + SDL2_image)
make test            # unit, perft, UCI, GUI logic and GUI integration tests (needs xvfb)
make perft           # standalone standard perft suite
make perft-deep      # optional deep perft values (~18 s here, 594M nodes)
make test-san        # engine + GUI tests under AddressSanitizer + UndefinedBehaviorSanitizer
make test-tsan       # optional ThreadSanitizer run (unit + quick perft + UCI)
make bench           # reproducible search benchmark and tactics suite
make help            # list targets
make clean
```

The engine and GUI are both compiled from `src/` into `build/`; the rules modules (`attacks`, `zobrist`, `board`, `movegen`) are shared through `build/libchesscore.a` so the GUI never re-implements chess rules. `make` alone intentionally builds only the engine (keeping the default build dependency-free and quick); `make all` is an alias for the engine target and `make all gui` builds both. The default build flags are `-O2 -g -std=c11 -Wall -Wextra -Wpedantic -pthread` (plus `-D_POSIX_C_SOURCE=200809L`); a clean build of both binaries produces no warnings.

The fixed magic constants in `src/magics.h` were generated once with the deterministic tool:

```sh
cc -O2 -std=c11 tools/gen_magics.c -o build/gen_magics && build/gen_magics > src/magics.h
```

## Graphical app (`mini-chess-gui`)

`mini-chess-gui` is a mouse-playable SDL2 board for the engine, written in C11 with no duplicated chess rules: it links the same `libchesscore.a` used to build `./mini-chess`, and plays against the engine as a real UCI client over pipes. The window is a 1120×760 logical layout (the window is resizable and scales uniformly): a 680×680 board with coordinates, highlights and pieces on the left, and a 360 px sidebar with title, status card, engine-info strip, controls and move history on the right.

![Checkmate detection in mini-chess-gui](docs/screenshots/gui-check.png)

*After `4. Qxf7#`: the black king's square is tinted red, the status card announces the result, the mating move is highlighted in the history and the result tag `1-0` is shown.*

### Running

```sh
make gui
./mini-chess-gui                                   # auto-detect engine, 1 s/move, play White
./mini-chess-gui --engine ./mini-chess --movetime 1500
./mini-chess-gui --fen "4k3/P7/8/8/8/8/8/4K3 w - - 0 1"   # start from a FEN
./mini-chess-gui --human-color black               # play Black; the engine moves first
./mini-chess-gui --help
```

| Option | Meaning |
| --- | --- |
| `--engine PATH` | UCI engine to spawn. Default: `mini-chess` next to the GUI binary, then `./mini-chess`, then `mini-chess` on `PATH`. |
| `--movetime MS` | Time budget per engine move, 10..600000 ms (default 1000). |
| `--fen FEN` | Start from a FEN instead of the initial position. The human plays the side to move unless `--human-color` is given. |
| `--human-color white\|black` | Side controlled by the mouse. Choosing Black flips the board so Black is at the bottom. |
| `--font PATH` | TrueType font for interface text and fallback chess glyphs (default: DejaVu Sans search). |
| `--assets DIR` | Directory containing the 12 piece sprites (`wK.png` … `bP.png`, default: search next to the executable, `./assets/pieces`, then the build-time source path). Also configurable with `MINI_CHESS_ASSETS`. |
| `--demo-moves "..."` | Space-separated UCI moves applied in order on startup (both sides). If it is the engine's turn afterwards, the engine computes a reply. |
| `--select SQUARE` | Pre-select a square for a demo/screenshot (e.g. `f3`). |
| `--demo` | Play `--demo-moves` (default: a short Italian setup) and continue interactively. |
| `--screenshot PATH` | Render a frame, save the actual framebuffer as PPM (`.ppm`) or PNG (other suffix, via ImageMagick), then exit. |
| `--smoke` | Run the built-in scripted smoke test (clicks, engine reply, undo, flip, play as Black, play as White) and exit. |
| `--script-file PATH` | Run a scripted UI session (headless tests; see below) and exit. |
| `--state-file PATH` | Atomically rewrite a small `key value` state file whenever the UI state changes (used by tooling/tests). |
| `--help` | Show usage and exit. |

Fonts and piece artwork: the GUI probes `/usr/share/fonts/TTF/DejaVuSans.ttf`, `/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf`, `/usr/share/fonts/dejavu/DejaVuSans.ttf` and a few common fallbacks, and requires a font that provides all Unicode chess glyphs U+2654..U+265F. If none is found it prints a clear install hint (`fonts-dejavu-core`) and exits with status 1. The pieces themselves are original Staunton-inspired vector designs drawn for this project under the MIT license: `assets/pieces/wK.svg` … `bP.svg` (256×256 viewBox, shared pedestal/baseline, dark outlines, soft gradients and highlights; black pieces carry a light rim so they stay legible on dark squares) and matching 256×256 transparent PNGs rasterized by `scripts/make-pieces.sh` (see `assets/pieces/README.md`). SDL2_image loads and caches one texture per piece (`IMG_INIT_PNG`, linear scaling via `SDL_HINT_RENDER_SCALE_QUALITY`/`SDL_SetTextureScaleMode`), and the same textures are drawn at 85 px on the board and inside the promotion picker. Assets are resolved at runtime via `--assets DIR` / `MINI_CHESS_ASSETS`, then `<executable dir>/assets/pieces`, then `./assets/pieces`, then the compile-time source path, so the GUI works from any working directory. If the sprites cannot be loaded (or SDL2_image lacks PNG support) it prints a warning and falls back to the original SDL2_ttf Unicode glyph rendering (cream fill with dark rim / near-black fill with light rim), so the GUI still works.

### Controls

- **Mouse board play** — click your piece: its square turns amber and legal destinations are drawn as translucent dots (quiet moves) or rings (captures, including en passant). Click a highlighted destination to play the move. Clicking the same piece again deselects it; clicking another of your pieces switches the selection; clicking an illegal or empty square clears the selection. While the engine is thinking (or after the game is over) board clicks are ignored. The last move's from/to squares get a warm highlight, and the king's square is tinted red whenever it is in check.
- **Promotion** — a pawn move to the last rank opens a centred picker with four large piece buttons (queen, rook, bishop, knight). Click one to play that promotion; clicking outside the picker or pressing `Esc` cancels it and keeps the pawn selected. Capturing promotions work the same way.
- **Sidebar buttons** — `New Game` resets to the configured start position (keeping your side and board orientation); `Undo` takes back the last full move (your move plus the engine's reply, or just your mating move after checkmate) and works during an engine search by stopping it cleanly; `Flip Board` toggles the view (also bound to the extra X1 mouse button, when present); `Play as White` / `Play as Black` start a new game as that side (choosing Black sets the board to Black's view and lets the engine open); `−` / `+` next to `Engine time` step through 100 ms, 250 ms, 500 ms, 1 s, 2 s, 5 s and 10 s per move.
- **Keyboard** — `N` new game, `U` undo, `F` flip board, `Esc` cancels an open promotion picker or quits, `Q` quits. The window close button works too.
- **History** — moves are listed in algebraic notation in numbered pairs (`1. e4 e5`, …) with the latest move highlighted in amber; the mouse wheel scrolls long games and new moves auto-scroll into view. A `1-0`, `0-1` or `½-½` tag appears in the header when the game ends.
- **Draw indicators** — besides check/checkmate/stalemate, the status card announces `Draw — fifty-move rule` (halfmove clock 100), `Draw — threefold repetition` (using the engine's position-history repetition count) and `Draw — insufficient material` (same helper as the engine). Checkmate takes precedence over draw rules.

The status card shows one of `Your move`, `Check!`, `Engine thinking…`, `Checkmate — you win`, `Checkmate — engine wins`, `Stalemate — draw`, `Draw — fifty-move rule`, `Draw — threefold repetition`, `Draw — insufficient material`, `Engine error` or `Engine timeout`, alongside a coloured side-to-move/game-over indicator. The strip below it is filled from the engine's UCI `info` lines as they arrive, e.g. `depth 7 · +0.10 · 316.1k nodes · 111 ms`, with the score converted to White's point of view (`M3` / `-M2` for mate scores) and an animated dot while searching. The engine name from the UCI handshake is recorded internally (`mini-chess 1.0`).

### Engine IPC and lifecycle

- The GUI spawns the engine with `fork` + pipes + `execv`/`execvp` (stderr of the child is sent to `/dev/null`), then performs a timed handshake: `uci` → wait for `uciok`, `isready` → wait for `readyok`, then `ucinewgame`. The engine's stderr stays out of the protocol stream, and `SIGPIPE` is ignored in the GUI.
- To search, it sends `position startpos moves …` (or `position fen <configured FEN> moves …`) followed by `go movetime <ms>`. Prefix parsing, legal move application and make/unmake stay entirely in the engine process.
- The engine's stdout pipe is non-blocking. The UI loop calls `read`/`poll` once per frame (≈60 FPS) and splits complete lines; there is no reader thread and no shared mutable state, so there are no locking races on the GUI side. Lines starting with `info ` update depth/seldepth/score/nodes/nps/time and PV in the sidebar; `bestmove` ends the search.
- The engine's best move is parsed and validated with the local rules core (`parse_uci_move`) before being applied. An illegal move or `0000` in a playable position surfaces as `Engine error` with the offending token in the info strip.
- If the user starts a new game, changes side, or undoes while a search is running, the GUI sends `stop` then `isready` and sets a barrier: any stale `bestmove` before the matching `readyok` is discarded, and only then is `ucinewgame` sent / the next search started. This keeps the protocol ordered without blocking the UI.
- Failures are visible, not fatal: a missing or non-executable engine (`could not start engine '…': No such file or directory` or the tried candidate list), a process that exits during handshake, a crash mid-search (`engine stopped unexpectedly: engine exited with status N` / signal), an illegal `bestmove`, and a hung search (watchdog at `2 × movetime + 3 s`, then kill) all set the status card to `Engine error` or `Engine timeout` while keeping the board responsive. The detail text appears in the info strip; `New Game` retries spawning the engine and clears the error. The human can still undo or start a new game after a failure.
- On normal exit, `Esc`/`Q`, window close, `SIGINT` or `SIGTERM`, the GUI sends `quit`, closes stdin, drains stdout, and waits for the child; if the engine does not exit within 400 ms it is sent `SIGTERM`, then `SIGKILL`, and always reaped with `waitpid`, so no engine or zombie is left behind. A timed-out search is killed and reaped immediately.

### Headless modes, screenshots and tests

The framebuffer is read back with `SDL_RenderReadPixels` (RGBA → P6 PPM). A `.ppm` target is written directly; any other suffix is converted to PNG with `magick` (or `convert`) using `-strip`, keeping the PNG free of metadata. If ImageMagick is missing, the tool reports it and leaves `<path>.ppm` next to the requested path.

```sh
# main README screenshot (selected knight with legal-move dots/ring, engine reply + info)
xvfb-run -a -w 0.3 -s "-screen 0 1280x800x24" ./mini-chess-gui --engine ./mini-chess --movetime 400 \
  --demo-moves "e2e4 e7e5 g1f3 b8c6 f1c4 f8c5 d2d3" --select f3 --screenshot docs/screenshots/gui.png

# checkmate screenshot
xvfb-run -a -w 0.3 -s "-screen 0 1280x800x24" ./mini-chess-gui --engine ./mini-chess --movetime 300 \
  --demo-moves "e2e4 e7e5 f1c4 b8c6 d1h5 g8f6 h5f7" --screenshot docs/screenshots/gui-check.png

# quick built-in round trip (mouse events through the real SDL queue + real engine)
xvfb-run -a -w 0.3 -s "-screen 0 1280x800x24" ./mini-chess-gui --smoke --engine ./mini-chess
```

`--demo-moves` applies its moves directly to the game state (both colours), then lets the engine reply if it is the engine's turn; `--select` shows the selection UI. `--screenshot` without any demo options captures the configured start position. `--smoke` uses a 150 ms search budget unless `--movetime` is given.

`--script-file` accepts one command per line (`#` comments allowed), all executed through the same SDL event queue and hit-testing as real input: `clicksq e2`, `click x y`, `clickpromo q|r|b|n|cancel`, `clickui new|undo|flip|white|black|time_dec|time_inc`, `key n|u|f|q|escape`, `wait_idle [ms]`, `wait_ms ms`, `wait_moves n [timeout]`, `wait_status timeout_ms text`, `expect_fen`, `expect_moves`, `expect_moves_count`, `expect_status`, `expect_selected`, `expect_legal e2e3,e2e4`, `expect_promo`, `expect_flip`, `expect_human`, `expect_engine_alive`, `expect_result`, `expect_error`, `expect_info`, `expect_thinking`, `screenshot PATH`, `print_state`. A failed expectation prints `SCRIPT ERROR (file:line): …`, exits with status 1 and still shuts the engine down cleanly.

The GUI test suite lives in two layers:

- **`tests/gui_logic_tests.c`** (C, no SDL/X needed): layout and board→pixel mapping for both orientations, button/promotion hit-testing, UCI `info`/`bestmove` parsing and White-POV score conversion, click/selection state machine, SAN (castling, disambiguation, captures, en passant, promotions, check/mate), promotion flow, check/checkmate/stalemate/fifty-move/threefold/insufficient-material detection, status/info formatting, undo for both colours, and the subprocess wrapper (spawn, handshake, real search, bestmove legality, crash detection, kill/reap, missing binary, default engine discovery). **993 checks**.
- **`tests/gui_tests.py`** (Python stdlib, runs every GUI under its own `xvfb-run` or private `Xvfb`): argument validation, `--smoke` with default engine discovery, scripted click→engine reply→undo→flip→new game, play as Black on a flipped board, promotion overlay cancel/choice/undo, checkmate demo + undo, PNG/PPM screenshot pixel validation (1120×760, non-blank, metadata clean) including the 12 SVG/PNG piece assets, sprite loading from a temporary cwd with an absolute binary path, explicit `--assets DIR`, and missing-assets glyph fallback (warning plus a visibly different but valid frame), missing engine, engine crash mid-search, hanging engine watchdog timeout, **real X11 mouse clicks and Escape via `xdotool`** (including a real click on Undo and Play as Black) with checks that the engine process disappears, and `SIGTERM` cleanup. **12 tests**.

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
  gui.c          SDL2/SDL2_ttf/SDL2_image rendering, event loop, demo/screenshot/script modes
  gui_logic.c/.h pure GUI state: layout mapping, clicks, promotion, SAN, status, UCI parsing
  gui_engine.c/.h fork/pipe UCI subprocess wrapper (non-blocking reads, clean shutdown)
tests/
  unit_tests.c      C engine unit test runner (3425 checks)
  perft_tests.c     standard/quick/deep perft suites
  chess_ref.py      independent literal chess rules model
  uci_tests.py      Python UCI integration tests (13 tests)
  gui_logic_tests.c C GUI logic + engine-wrapper tests (993 checks)
  gui_tests.py      Python GUI integration tests under Xvfb / xdotool (12 tests)
assets/
  pieces/
    wK.svg … bP.svg  original vector piece designs (256×256 viewBox, MIT)
    wK.png … bP.png  256×256 transparent sprites rasterized from the SVGs
    README.md        artwork/regeneration notes
scripts/
  make-pieces.sh  rasterizes assets/pieces/*.svg to 256×256 PNGs (rsvg-convert/ImageMagick)
docs/
  screenshots/
    gui.png         main README screenshot (selection, legal moves, engine info, history)
    gui-check.png   checkmate / check-highlight screenshot
tools/
  gen_magics.c   deterministic magic-finder used to produce src/magics.h
  benchmark.py   fixed-depth/time benchmarks and tactics suite
```

The build produces the engine `./mini-chess` (default target), the graphical app `./mini-chess-gui` (`make gui`), shared rules objects/`build/libchesscore.a`, and test binaries under `build/`. `make clean` removes build artifacts and binaries but never the checked-in assets or screenshots.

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

`make test` builds the engine and GUI and runs five layers:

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

4. **GUI logic and engine-wrapper tests** (`tests/gui_logic_tests.c`, **993 checks**): board-to-pixel mapping in both orientations and inverted hit-testing; button/promotion hit rectangles; UCI `info`/`bestmove` parsing with White-POV score conversion; initial state, click selection, switching, deselecting and illegal-click handling; SAN generation (castling, file/rank disambiguation, captures, en passant, promotions, check/mate); promotion overlay open/cancel/choose for Q/R/B/N and capture promotions; check, checkmate for either side, stalemate, fifty-move, checkmate precedence over fifty-move, threefold repetition and insufficient material; status and engine-info text formatting; undo of human/engine move pairs for both colours and after checkmate; explicit human colour and FEN reset behaviour; and the engine wrapper against the real `./mini-chess` binary (spawn, UCI handshake, `go movetime`, bestmove legality, missing binary error, exit-during-handshake, mid-search SIGKILL detection and reaping, `gui_engine_kill`, default discovery).

5. **GUI integration tests** (`tests/gui_tests.py`, **12 tests**, Python stdlib): each GUI runs under `xvfb-run` with `-w 0.3` (or a private `Xvfb` for the X11 input tests), never on an existing display. They check help/argument errors; the built-in `--smoke` flow and default engine discovery; scripted mouse clicks through SDL's event queue with a real engine reply; play as Black with flipped board and engine's first move; undo via button and `U` key; promotion overlay cancel/choice and engine reply after promoting; Scholar's-mate demo, undo and New Game; PNG/PPM `--screenshot` readback (1120×760, pixel variance/colour checks, no text metadata); piece-asset presence (12 SVG + 12 256×256 PNG with transparent channel and metadata-clean chunks), sprite loading from a temporary cwd via absolute path and via `--assets DIR` (pixel-identical frames), and missing-sprites fallback (clear warning, exit 0, valid frame that differs from the sprite rendering); missing-engine and crash-during-search error states; hanging-engine watchdog timeout; **real X11 mouse clicks and `Escape` via `xdotool`** (e2→e4 with an engine reply, Undo button, Play as Black button, flipped-board e7→e5) verifying the state file and that the engine child process is gone after exit; and `SIGTERM` cleanup of the engine child.

### Final verification runs on this machine

- `make test`: unit tests **3425 checks / 0 failures**; perft **31/31** (16,590,421 nodes, 479 ms); Python UCI **13/13 passed**; GUI logic **993 checks / 0 failures**; GUI integration **12/12 passed** (14.8 s, including the sprite-path/fallback checks and the engine-watchdog test).
- `make test-san` (ASan + UBSan, `detect_leaks=1`, GUI binary and logic tests also built with sanitizers): unit **3425 / 0**; standard perft **31/31** (2,198 ms, ~7.5M NPS under sanitizers); Python UCI **13/13 passed**; GUI logic **993 / 0**; GUI integration **12/12 passed** (17.3 s, including sprite loading and glyph fallback); no sanitizer, leak or undefined-behaviour findings.
- `make test-tsan` (ThreadSanitizer): unit **3425 / 0**; quick perft **20/20**; Python UCI **13/13 passed** (including concurrent `isready`/`stop`/`quit`/self-play scenarios), no races reported.
- Python UCI suite repeated 10 consecutive times on the `-O2` binary: **13/13 passed every run**.
- `make perft-deep`: **6/6** deep values, 593,631,134 nodes in 17,651 ms.
- Clean build of `make -j$(nproc) all gui` with `-Wall -Wextra -Wpedantic`: no warnings.

CI (`.github/workflows/ci.yml`) installs `libsdl2-dev libsdl2-ttf-dev libsdl2-image-dev xvfb imagemagick xdotool fonts-dejavu-core`, builds with `make -j$(nproc) all gui`, and runs `make test`, `make perft` and `make test-san`. The deep perft and TSan targets are intentionally optional/local to keep CI time and runner variance modest.

## Limitations and roadmap

Honest scope of the current implementation:

- **Single-threaded search.** The second thread is the UCI command/reader separation, not parallelism; there is no Lazy SMP/thread pool and no UCI `Threads` option.
- **Classical search/eval, no learning.** No NNUE or neural evaluation, no opening book, no endgame tablebases, no MultiPV, no pondering (`ponder` token is ignored), no Chess960 and no `go mate`.
- **Modest pruning/extensions.** Features are deliberately conservative; there is no aspiration window, futility pruning, reverse futility, SEE-based capture pruning/ordering, or mobility term in evaluation. The tactics suite is small and no formal Elo measurement is claimed.
- **Repetition/draw conventions.** The search treats a twofold repetition as a draw and uses the fifty-move count at 100 halfmoves; the public helper can test exact threefold repetition, but UCI play does not adjudicate or announce draws (GUIs do). En-passant files are recorded/hashes after any double push per standard FEN, even without an adjacent capturer.
- **FEN leniency/validation boundaries.** Four/five-field FENs are accepted with defaulted clocks, and castling letters may be given in any order; deeper retrograde legality (e.g., impossible check histories or all promoted-material histories) is not exhaustively proven.
- **Hash and time management.** `Hash` is 1..4096 MiB and is resized/cleared synchronously after joining a search. Time allocation is a simple heuristic, not a trained time manager; `movetime` deliberately uses 90% of the budget and the last aborted iteration is discarded.
- **Platform.** POSIX (pthreads, `clock_gettime`, `getline`, `strtok_r`, `fork`/`exec`); not a Windows-native build.
- **GUI scope.** `mini-chess-gui` uses SDL2 + SDL2_ttf + SDL2_image with bundled original PNG piece sprites and a system font for interface text (and fallback glyphs; no font is bundled); it has click-click movement rather than drag-and-drop, no sounds, no chess clocks, and no PGN/FEN export or copy button. It plays the engine at a fixed per-move time budget (presets or `--movetime`) rather than managing a game clock, and uses a single engine process. Draws are adjudicated from the engine's rules helpers as described above (threefold is claimed as soon as the position occurs for the third time).

Natural next steps: mobility and king-attack evaluation terms, SEE and better capture pruning, aspiration windows and futility pruning, depth-based history aging, optional opening book, MultiPV, pondering, eventually multi-threaded search (Lazy SMP), and GUI conveniences such as drag-and-drop, clocks, PGN/FEN export, and sound.

## License

MIT License. Copyright (c) 2026 rotr1926-boop. See [LICENSE](LICENSE).
