#!/usr/bin/env python3
"""Integration tests for the mini-chess-gui SDL2 front end (stdlib only).

Every GUI run uses xvfb-run (or a private Xvfb for the xdotool test), never an
existing display.  Tests cover screenshots (real framebuffer readback), the
scripted UI click/selection/status path, engine round trips, promotion,
undo/flip/new game/side selection, graceful engine failure modes, and real X11
mouse clicks via xdotool with checks for clean child-process cleanup.
"""

import os
import re
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import traceback

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)


def resolve_bin(env_name, default_name):
    value = os.environ.get(env_name)
    if not value:
        value = os.path.join(REPO, default_name)
    if not os.path.isabs(value) and not os.path.exists(value):
        value = os.path.join(REPO, value)
    return os.path.abspath(value)


GUI = resolve_bin("MINI_CHESS_GUI", "mini-chess-gui")
ENGINE = resolve_bin("MINI_CHESS_BIN", "mini-chess")
FORBIDDEN = "t" + "iu"  # must never appear in repository files or metadata

XVFB_ARGS = ["xvfb-run", "-a", "-w", "0.3", "-s", "-screen 0 1280x800x24"]


class TestFailure(Exception):
    pass


def require(cond, msg):
    if not cond:
        raise TestFailure(msg)


def run_gui(args, engine=ENGINE, timeout=30, cwd=REPO):
    """Runs the GUI under xvfb-run and returns (returncode, stdout, stderr)."""
    cmd = list(XVFB_ARGS) + [GUI]
    if engine is not None:
        cmd += ["--engine", engine]
    cmd += list(args)
    proc = subprocess.Popen(
        cmd,
        cwd=cwd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        start_new_session=True,
    )
    try:
        out, err = proc.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        out, err = proc.communicate()
        raise TestFailure(
            f"GUI run timed out after {timeout}s: {' '.join(args)}\n"
            f"stdout:\n{out}\nstderr:\n{err}"
        )
    return proc.returncode, out, err


def run_script(script_text, args=(), engine=ENGINE, timeout=35):
    with tempfile.TemporaryDirectory(prefix="mc-gui-test-") as td:
        sp = os.path.join(td, "test.script")
        with open(sp, "w", encoding="utf-8") as f:
            f.write(script_text)
        rc, out, err = run_gui(list(args) + ["--script-file", sp], engine=engine, timeout=timeout)
    return rc, out, err


def assert_rc(rc, err, expect=0, context=""):
    require(rc == expect, f"{context}: exit code {rc}, expected {expect}\nstderr:\n{err}")


def parse_states(stdout):
    """Parses 'STATE key value' output blocks (one block ends at movetime)."""
    blocks = []
    cur = {}
    for line in stdout.splitlines():
        if not line.startswith("STATE "):
            continue
        key, _, val = line[6:].partition(" ")
        cur[key] = val
        if key == "movetime":
            blocks.append(cur)
            cur = {}
    return blocks


def parse_png(path):
    data = open(path, "rb").read()
    require(data[:8] == b"\x89PNG\r\n\x1a\n", "not a PNG file")
    pos = 8
    chunks = []
    while pos + 8 <= len(data):
        ln = struct.unpack(">I", data[pos:pos + 4])[0]
        typ = data[pos + 4:pos + 8]
        payload = data[pos + 8:pos + 8 + ln]
        pos += 12 + ln
        chunks.append((typ, payload))
    require(chunks and chunks[0][0] == b"IHDR", "missing IHDR")
    w, h = struct.unpack(">II", chunks[0][1][:8])
    bit_depth, color_type = chunks[0][1][8], chunks[0][1][9]
    idat = b"".join(p for t, p in chunks if t == b"IDAT")
    text = b" ".join(p for t, p in chunks if t in (b"tEXt", b"iTXt", b"zTXt"))
    return {"w": w, "h": h, "size": len(data), "idat": len(idat), "text": text,
            "bit_depth": bit_depth, "color_type": color_type}


def tool_path(name):
    return shutil.which(name)


def assert_nonblank_png(path, context=""):
    info = parse_png(path)
    require((info["w"], info["h"]) == (1120, 760),
            f"{context}: PNG dimensions {info['w']}x{info['h']}, expected 1120x760")
    require(info["size"] > 30000, f"{context}: PNG suspiciously small ({info['size']} bytes)")
    require(info["idat"] > 5000, f"{context}: PNG image data suspiciously small")
    text = info["text"].lower()
    require(FORBIDDEN.encode() not in text, f"{context}: forbidden metadata text in PNG")
    magick = tool_path("magick") or tool_path("convert")
    if magick:
        r = subprocess.run(
            [magick, path, "-format", "%[fx:standard_deviation] %[fx:mean]", "info:"],
            capture_output=True, text=True,
        )
        require(r.returncode == 0, f"{context}: ImageMagick identify failed: {r.stderr}")
        sd_s, mean_s = r.stdout.strip().split()
        sd, mean = float(sd_s), float(mean_s)
        require(sd > 0.05, f"{context}: PNG looks blank (stddev {sd:.3f})")
        require(0.02 < mean < 0.98, f"{context}: PNG looks degenerate (mean {mean:.3f})")
        # PNG truly decodes and is RGB at the expected size.
        r = subprocess.run([magick, path, "-format", "%w %h", "info:"],
                           capture_output=True, text=True)
        require(r.stdout.strip() == "1120 760", f"{context}: decoded size {r.stdout!r}")
    return info


def read_ppm(path):
    with open(path, "rb") as f:
        data = f.read()
    require(data[:2] == b"P6", "not a binary PPM")
    tokens = []
    pos = 2
    while len(tokens) < 3:
        while pos < len(data) and data[pos:pos + 1].isspace():
            pos += 1
        if data[pos:pos + 1] == b"#":
            while data[pos:pos + 1] != b"\n":
                pos += 1
            continue
        start = pos
        while pos < len(data) and not data[pos:pos + 1].isspace():
            pos += 1
        tokens.append(data[start:pos])
    pos += 1  # single whitespace after maxval
    w, h, maxv = int(tokens[0]), int(tokens[1]), int(tokens[2])
    require(maxv == 255, "PPM maxval not 255")
    pixels = data[pos:]
    require(len(pixels) == w * h * 3, f"PPM payload size {len(pixels)} != {w*h*3}")
    return w, h, pixels


def assert_nonblank_ppm(path, context=""):
    w, h, pixels = read_ppm(path)
    require((w, h) == (1120, 760), f"{context}: PPM dimensions {w}x{h}, expected 1120x760")
    # Background pixel at the top-left should be the dark theme colour.
    bg = tuple(pixels[0:3])
    require(bg == (18, 21, 29), f"{context}: unexpected background pixel {bg}")
    # Sample the image for colour variety and brightness spread.
    vals = []
    unique = set()
    step = 97 * 3
    for off in range(0, len(pixels) - 3, step):
        r, g, b = pixels[off], pixels[off + 1], pixels[off + 2]
        unique.add((r // 8, g // 8, b // 8))
        vals.append((r + g + b) / 3.0)
    mean = sum(vals) / len(vals)
    var = sum((v - mean) ** 2 for v in vals) / len(vals)
    require(len(unique) > 40, f"{context}: too few colours ({len(unique)}); image may be blank")
    require(var > 200.0, f"{context}: brightness variance too low ({var:.1f})")
    # Sanity check some known UI colours: light square near a8 (empty when startpos? no,
    # piece there; sample the dark board frame instead) and a sidebar panel pixel.
    return w, h


def fake_engine_script(td, name, body):
    path = os.path.join(td, name)
    with open(path, "w", encoding="utf-8") as f:
        f.write(body)
    os.chmod(path, 0o755)
    return path


# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------

def test_help_and_argument_errors():
    r = subprocess.run([GUI, "--help"], cwd=REPO, capture_output=True, text=True, timeout=10)
    require(r.returncode == 0, f"--help exit {r.returncode}")
    for flag in ("--engine", "--movetime", "--fen", "--assets", "--screenshot",
                 "--script-file", "--smoke"):
        require(flag in r.stdout, f"--help does not mention {flag}")
    r = subprocess.run([GUI, "--fen", "not-a-fen", "--screenshot", "/tmp/never.ppm"],
                       cwd=REPO, capture_output=True, text=True, timeout=10)
    require(r.returncode == 2, f"invalid FEN should exit 2, got {r.returncode}")
    require("invalid FEN" in r.stderr, f"missing invalid FEN message: {r.stderr}")
    r = subprocess.run([GUI, "--movetime", "5"], cwd=REPO, capture_output=True, text=True, timeout=10)
    require(r.returncode == 2, f"bad movetime should exit 2, got {r.returncode}")
    r = subprocess.run([GUI, "--bogus-option"], cwd=REPO, capture_output=True, text=True, timeout=10)
    require(r.returncode == 2, f"unknown option should exit 2, got {r.returncode}")


def test_smoke_and_default_engine_discovery():
    # No --engine: the GUI must find ./mini-chess next to itself / in cwd.
    rc, out, err = run_gui(["--smoke", "--movetime", "100"], engine=None, timeout=25)
    assert_rc(rc, err, 0, "smoke/default discovery")
    require(out.strip() == "" or "STATE" not in out, f"unexpected stdout from smoke: {out!r}")


def test_scripted_click_roundtrip_undo_flip():
    rc, out, err = run_script(
        """
        # click-to-move round trip with a real engine reply
        expect_status Your move
        expect_moves_count 0
        clicksq e2
        expect_selected e2
        expect_legal e2e3,e2e4
        clicksq e4
        wait_idle 15000
        expect_moves_count 2
        expect_status Your move
        expect_engine_alive 1
        expect_thinking 0
        expect_info depth
        print_state
        clickui undo
        expect_moves_count 0
        expect_status Your move
        expect_selected none
        expect_legal -
        clickui undo
        expect_moves_count 0
        clickui flip
        expect_flip 1
        key f
        expect_flip 0
        key n
        expect_moves_count 0
        expect_status Your move
        """,
        args=["--movetime", "100"],
    )
    assert_rc(rc, err, 0, "scripted roundtrip")
    states = parse_states(out)
    require(len(states) == 1, f"expected one state block, got {len(states)}")
    st = states[0]
    require(st["moves"].split()[0] == "e2e4", f"human move missing: {st['moves']}")
    require(st["moves_count"] == "2", f"engine did not reply: {st['moves_count']}")
    require(st["status"] == "Your move", f"unexpected status: {st['status']}")
    require(st["thinking"] == "0", "still thinking after wait_idle")
    require(st["engine_alive"] == "1", "engine not alive")
    require("depth" in st["info"], f"no engine info recorded: {st['info']}")


def test_play_as_black_flipped_board_and_undo():
    rc, out, err = run_script(
        """
        clickui black
        wait_idle 15000
        expect_human Black
        expect_flip 1
        expect_moves_count 1
        expect_status Your move
        expect_engine_alive 1
        clickui undo
        expect_moves_count 1
        clicksq e7
        expect_selected e7
        expect_legal e7e5,e7e6
        clicksq e5
        wait_idle 15000
        expect_moves_count 3
        expect_status Your move
        print_state
        key u
        expect_moves_count 1
        expect_human Black
        expect_flip 1
        clickui white
        expect_human White
        expect_flip 0
        expect_moves_count 0
        expect_status Your move
        """,
        args=["--movetime", "100"],
    )
    assert_rc(rc, err, 0, "play as black")
    states = parse_states(out)
    require(len(states) == 1, f"expected one state block, got {len(states)}")
    st = states[0]
    moves = st["moves"].split()
    require(len(moves) == 3, f"expected 3 plies (engine, human, engine), got {moves}")
    require(moves[1] == "e7e5", f"human move e7e5 missing: {moves}")
    require(st["human"] == "Black" and st["flip"] == "1", "black/flip state wrong")
    require(st["status"] == "Your move", f"unexpected status: {st['status']}")


def test_promotion_overlay_and_choice():
    with tempfile.TemporaryDirectory(prefix="mc-gui-promo-") as td:
        png = os.path.join(td, "promo.png")
        script = f"""
        clicksq a7
        expect_selected a7
        expect_legal a7a8b,a7a8n,a7a8q,a7a8r
        clicksq a8
        expect_promo 1
        expect_moves_count 0
        screenshot {png}
        clickpromo cancel
        expect_promo 0
        expect_selected a7
        expect_moves_count 0
        clicksq a8
        expect_promo 1
        clicksq a1
        expect_promo 0
        expect_selected a7
        clicksq a8
        expect_promo 1
        clickpromo n
        expect_promo 0
        expect_moves a7a8n
        expect_result material
        expect_status Draw — insufficient material
        clickui undo
        expect_moves_count 0
        expect_result ongoing
        expect_status Your move
        clickui new
        expect_moves_count 0
        clicksq a7
        expect_selected a7
        clicksq a8
        expect_promo 1
        clickpromo q
        expect_promo 0
        expect_moves a7a8q
        expect_selected none
        wait_idle 15000
        expect_moves_count 2
        expect_status Your move
        expect_engine_alive 1
        print_state
        clickui undo
        expect_moves_count 0
        expect_selected none
        """
        rc, out, err = run_script(
            script,
            args=["--fen", "4k3/P7/8/8/8/8/8/4K3 w - - 0 1", "--movetime", "100"],
            timeout=35,
        )
        assert_rc(rc, err, 0, "promotion overlay")
        states = parse_states(out)
        require(len(states) == 1, f"expected one state block, got {len(states)}")
        moves = states[0]["moves"].split()
        require(moves[0] == "a7a8q", f"promotion missing: {moves}")
        require(len(moves) == 2, f"engine did not reply after promotion: {moves}")
        require(states[0]["status"] == "Your move", f"status: {states[0]['status']}")
        assert_nonblank_png(png, "promotion overlay screenshot")


def test_checkmate_demo_and_undo():
    with tempfile.TemporaryDirectory(prefix="mc-gui-mate-") as td:
        png = os.path.join(td, "mate.png")
        script = f"""
        expect_status Checkmate — you win
        expect_result checkmate
        expect_moves_count 7
        expect_moves e2e4 e7e5 f1c4 b8c6 d1h5 g8f6 h5f7
        screenshot {png}
        clickui undo
        expect_moves_count 6
        expect_result ongoing
        expect_status Your move
        clicksq g1
        expect_selected g1
        expect_legal g1e2,g1f3,g1h3
        key n
        expect_moves_count 0
        expect_status Your move
        """
        rc, out, err = run_script(
            script,
            args=[
                "--movetime", "100",
                "--demo-moves", "e2e4 e7e5 f1c4 b8c6 d1h5 g8f6 h5f7",
            ],
            timeout=25,
        )
        assert_rc(rc, err, 0, "checkmate demo")
        assert_nonblank_png(png, "checkmate screenshot")


def test_screenshot_modes():
    with tempfile.TemporaryDirectory(prefix="mc-gui-shot-") as td:
        png = os.path.join(td, "demo.png")
        ppm = os.path.join(td, "demo.ppm")
        moves = "e2e4 e7e5 g1f3 b8c6 f1c4 f8c5 d2d3"
        rc, out, err = run_gui(
            ["--movetime", "120", "--demo-moves", moves, "--select", "c3", "--screenshot", png],
            timeout=30,
        )
        assert_rc(rc, err, 0, "png screenshot")
        require("screenshot saved" in out, f"missing screenshot message: {out!r}")
        assert_nonblank_png(png, "demo screenshot")
        # No leftover temporary PPM next to the PNG.
        require(not os.path.exists(png + ".tmp.ppm"), "temporary PPM was not cleaned up")

        rc, out, err = run_gui(
            ["--movetime", "100", "--demo-moves", "e2e4 e7e5", "--screenshot", ppm],
            timeout=25,
        )
        assert_rc(rc, err, 0, "ppm screenshot")
        assert_nonblank_ppm(ppm, "ppm screenshot")

        # FEN start with --human-color override: black human, engine White to move,
        # screenshot captures the board ready for the engine's first move.
        fenshot = os.path.join(td, "fen.png")
        rc, out, err = run_gui(
            [
                "--movetime", "100",
                "--fen", "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
                "--human-color", "black",
                "--screenshot", fenshot,
            ],
            timeout=25,
        )
        assert_rc(rc, err, 0, "fen black screenshot")
        assert_nonblank_png(fenshot, "fen screenshot")

        # Piece sprites: 12 SVG + 12 transparent 256x256 PNG assets, free of text metadata.
        assets = os.path.join(REPO, "assets", "pieces")
        require(os.path.isdir(assets), f"missing piece asset directory {assets}")
        for color in ("w", "b"):
            for piece in "KQRBNP":
                svg = os.path.join(assets, color + piece + ".svg")
                png = os.path.join(assets, color + piece + ".png")
                require(os.path.isfile(svg), f"missing piece SVG {svg}")
                require(os.path.isfile(png), f"missing piece PNG {png}")
                with open(svg, "r", encoding="utf-8") as f:
                    svg_text = f.read()
                require("<svg" in svg_text and 'viewBox="0 0 256 256"' in svg_text,
                        f"unexpected SVG header in {svg}")
                info = parse_png(png)
                require((info["w"], info["h"]) == (256, 256),
                        f"{png}: expected 256x256, got {info['w']}x{info['h']}")
                require(info["bit_depth"] == 8 and info["color_type"] == 6,
                        f"{png}: expected 8-bit RGBA, got depth {info['bit_depth']} type {info['color_type']}")
                require(info["size"] > 2000, f"{png}: sprite suspiciously small")
                require(FORBIDDEN.encode() not in info["text"].lower(),
                        f"{png}: forbidden metadata text in sprite")

        # Running from a temp cwd through the absolute binary path still finds
        # the sprites (relative to the executable or build-time source tree),
        # and explicit --assets DIR reproduces the same frame pixel for pixel.
        cwd_ppm = os.path.join(td, "cwd_start.ppm")
        rc, out, err = run_gui(
            ["--screenshot", cwd_ppm], engine=None, timeout=25, cwd=td
        )
        assert_rc(rc, err, 0, "screenshot from temp cwd")
        require("falling back" not in err, f"sprites failed to load from temp cwd: {err}")
        assert_nonblank_ppm(cwd_ppm, "temp-cwd sprite screenshot")
        explicit_ppm = os.path.join(td, "explicit_start.ppm")
        rc, out, err = run_gui(
            ["--assets", assets, "--screenshot", explicit_ppm],
            engine=None, timeout=25, cwd=td,
        )
        assert_rc(rc, err, 0, "screenshot with explicit --assets")
        require("falling back" not in err, f"explicit --assets failed: {err}")
        w1, h1, px1 = read_ppm(cwd_ppm)
        w2, h2, px2 = read_ppm(explicit_ppm)
        require((w1, h1) == (w2, h2) and px1 == px2,
                "temp-cwd and explicit --assets screenshots differ")

        # Missing sprites: warn clearly and fall back to Unicode glyphs, still
        # producing a valid frame with different piece pixels and exit code 0.
        fallback_ppm = os.path.join(td, "fallback_start.ppm")
        rc, out, err = run_gui(
            ["--assets", os.path.join(td, "no-such-assets"), "--screenshot", fallback_ppm],
            engine=None, timeout=25, cwd=td,
        )
        assert_rc(rc, err, 0, "missing sprites fallback")
        require("falling back to Unicode chess glyphs" in err,
                f"missing fallback warning: {err!r}")
        assert_nonblank_ppm(fallback_ppm, "glyph-fallback screenshot")
        _, _, pxf = read_ppm(fallback_ppm)
        require(len(pxf) == len(px1), "fallback screenshot size changed")
        diff = sum(1 for a, b in zip(px1[::11], pxf[::11]) if a != b)
        require(diff > 200, f"fallback glyph frame did not differ from sprite frame ({diff})")


def test_engine_missing_is_graceful():
    with tempfile.TemporaryDirectory(prefix="mc-gui-missing-") as td:
        shot = os.path.join(td, "missing.ppm")
        script = f"""
        expect_engine_alive 0
        expect_status Engine error
        expect_error could not start engine
        expect_moves_count 0
        clickui new
        expect_engine_alive 0
        expect_status Engine error
        print_state
        screenshot {shot}
        """
        rc, out, err = run_script(
            script,
            args=[],
            engine="/nonexistent/dir/mini-chess-engine",
            timeout=20,
        )
        assert_rc(rc, err, 0, "missing engine")
        require("could not start engine" in err, f"missing engine message not on stderr: {err}")
        states = parse_states(out)
        require(len(states) == 1, f"expected one state block, got {len(states)}")
        st = states[0]
        require(st["engine_alive"] == "0" and st["engine_pid"] == "-1",
                f"engine should be absent: {st}")
        require("could not start engine" in st["error"], f"error detail: {st['error']}")
        assert_nonblank_ppm(shot, "missing-engine screenshot")

        # --screenshot with a missing engine still produces a frame and exits 0.
        shot2 = os.path.join(td, "missing2.png")
        rc, out, err = run_gui(["--screenshot", shot2], engine="/nonexistent/x", timeout=20)
        assert_rc(rc, err, 0, "missing engine screenshot")
        assert_nonblank_png(shot2, "missing-engine png")


def test_engine_crash_midsearch_is_graceful():
    with tempfile.TemporaryDirectory(prefix="mc-gui-crash-") as td:
        crashy = fake_engine_script(
            td,
            "crashy-engine",
            "#!/usr/bin/env python3\n"
            "import sys\n"
            "for line in sys.stdin:\n"
            "    line = line.strip()\n"
            "    if line == 'uci':\n"
            "        print('id name crashy 1.0', flush=True)\n"
            "        print('uciok', flush=True)\n"
            "    elif line == 'isready':\n"
            "        print('readyok', flush=True)\n"
            "    elif line.startswith('go'):\n"
            "        print('info depth 1 seldepth 1 score cp 5 nodes 10 nps 100 time 1 pv e7e5', flush=True)\n"
            "        sys.exit(3)\n",
        )
        shot = os.path.join(td, "crash.ppm")
        script = f"""
        expect_status Your move
        expect_engine_alive 1
        clicksq d2
        expect_selected d2
        clicksq d4
        wait_status 5000 Engine error
        expect_engine_alive 0
        expect_error exited with status 3
        expect_status Engine error
        expect_result ongoing
        expect_moves_count 1
        expect_moves d2d4
        print_state
        screenshot {shot}
        clickui undo
        expect_moves_count 0
        """
        rc, out, err = run_script(script, args=["--movetime", "100"], engine=crashy, timeout=20)
        assert_rc(rc, err, 0, "crashing engine")
        states = parse_states(out)
        require(len(states) == 1, f"expected one state block, got {len(states)}")
        st = states[0]
        require(st["engine_alive"] == "0" and st["engine_pid"] == "-1",
                f"crashed engine should be reaped: {st}")
        require("exited with status 3" in st["error"], f"error detail: {st['error']}")
        assert_nonblank_ppm(shot, "crash screenshot")


def test_engine_timeout_is_graceful():
    with tempfile.TemporaryDirectory(prefix="mc-gui-hang-") as td:
        sleepy = fake_engine_script(
            td,
            "sleepy-engine",
            "#!/usr/bin/env python3\n"
            "import sys, time\n"
            "for line in sys.stdin:\n"
            "    line = line.strip()\n"
            "    if line == 'uci':\n"
            "        print('id name sleepy 1.0', flush=True)\n"
            "        print('uciok', flush=True)\n"
            "    elif line == 'isready':\n"
            "        print('readyok', flush=True)\n"
            "    elif line.startswith('go'):\n"
            "        time.sleep(30)\n",
        )
        script = """
        expect_status Your move
        clicksq e2
        clicksq e4
        wait_status 9000 Engine timeout
        expect_engine_alive 0
        expect_error timed out
        expect_status Engine timeout
        expect_result ongoing
        print_state
        """
        rc, out, err = run_script(script, args=["--movetime", "100"], engine=sleepy, timeout=20)
        assert_rc(rc, err, 0, "hanging engine")
        states = parse_states(out)
        require(len(states) == 1, f"expected one state block, got {len(states)}")
        st = states[0]
        require(st["engine_alive"] == "0" and st["engine_pid"] == "-1",
                f"timed-out engine should be killed/reaped: {st}")
        require("timed out" in st["error"], f"error detail: {st['error']}")


def _live_pid(pid):
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True


def _wait_for(predicate, timeout=8.0, interval=0.03, desc="condition"):
    deadline = time.time() + timeout
    while time.time() < deadline:
        val = predicate()
        if val:
            return val
        time.sleep(interval)
    raise TestFailure(f"timed out waiting for {desc}")


def _read_state_file(path):
    if not os.path.exists(path):
        return None
    try:
        with open(path, "r", encoding="utf-8") as f:
            data = {}
            for line in f:
                line = line.rstrip("\n")
                key, _, val = line.partition(" ")
                data[key] = val
            return data
    except OSError:
        return None


def test_xdotool_real_clicks_and_clean_exit():
    """Drives the real interactive GUI with X11 mouse/keyboard events."""
    xdotool = tool_path("xdotool")
    xvfb = tool_path("Xvfb")
    require(xdotool and xvfb, "xdotool and Xvfb are required for the real-click test")
    with tempfile.TemporaryDirectory(prefix="mc-gui-x11-") as td:
        state_path = os.path.join(td, "state.txt")
        display_num = None
        for cand in range(90, 140):
            if not os.path.exists(f"/tmp/.X11-unix/X{cand}"):
                display_num = cand
                break
        require(display_num is not None, "no free X display number found")
        display = f":{display_num}"
        env = os.environ.copy()
        env["DISPLAY"] = display
        xvfb_proc = subprocess.Popen(
            [xvfb, display, "-screen", "0", "1280x800x24", "-nolisten", "tcp"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            start_new_session=True,
        )
        gui_proc = None
        try:
            _wait_for(lambda: os.path.exists(f"/tmp/.X11-unix/X{display_num}"),
                      timeout=5.0, desc="Xvfb socket")
            time.sleep(0.15)
            gui_proc = subprocess.Popen(
                [GUI, "--engine", ENGINE, "--movetime", "120", "--state-file", state_path],
                cwd=REPO, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                text=True, start_new_session=True,
            )
            state = _wait_for(lambda: _read_state_file(state_path), timeout=8.0,
                              desc="state file")
            _wait_for(lambda: (_read_state_file(state_path) or {}).get("engine_alive") == "1",
                      timeout=8.0, desc="engine ready")
            state = _read_state_file(state_path)
            engine_pid = int(state["engine_pid"])
            require(engine_pid > 0, f"bad engine pid in state: {state}")
            require(_live_pid(engine_pid), "engine process should be alive")

            wid = subprocess.run(
                [xdotool, "search", "--sync", "--onlyvisible", "--name", "^mini-chess$"],
                env=env, capture_output=True, text=True, timeout=8,
            ).stdout.split()
            require(wid, "could not find GUI window")
            win = wid[-1]
            geom_out = subprocess.run(
                [xdotool, "getwindowgeometry", "--shell", win],
                env=env, capture_output=True, text=True, timeout=5,
            ).stdout
            geom = {}
            for line in geom_out.splitlines():
                if "=" in line:
                    k, v = line.split("=", 1)
                    geom[k] = v
            wx, wy = int(geom["X"]), int(geom["Y"])
            ww, wh = int(geom["WIDTH"]), int(geom["HEIGHT"])
            sx, sy = ww / 1120.0, wh / 760.0

            def abs_xy(lx, ly):
                return int(round(wx + lx * sx)), int(round(wy + ly * sy))

            def square_xy(sq, flipped=False):
                file = ord(sq[0]) - ord("a")
                rank = int(sq[1]) - 1
                col = 7 - file if flipped else file
                row = rank if flipped else 7 - rank
                return abs_xy(28 + col * 85 + 42, 40 + row * 85 + 42)

            def click(x, y):
                subprocess.run([xdotool, "mousemove", str(x), str(y), "click", "1"],
                               env=env, check=True, timeout=5)

            # Real mouse: select e2, then play e4.
            click(*square_xy("e2"))
            _wait_for(lambda: (_read_state_file(state_path) or {}).get("selected") == "e2",
                      timeout=5.0, desc="e2 selected")
            state = _read_state_file(state_path)
            require(state["legal"] == "e2e3,e2e4", f"legal dots wrong: {state['legal']}")
            click(*square_xy("e4"))
            _wait_for(lambda: (_read_state_file(state_path) or {}).get("moves_count") in ("2",),
                      timeout=10.0, desc="engine reply")
            state = _read_state_file(state_path)
            moves = state["moves"].split()
            require(moves[0] == "e2e4" and len(moves) == 2, f"moves after click: {moves}")
            require(state["status"] == "Your move" and state["thinking"] == "0",
                    f"unexpected state after reply: {state}")

            # Real mouse on the Undo button: back to the initial position.
            click(*abs_xy(909, 281))
            _wait_for(lambda: (_read_state_file(state_path) or {}).get("moves_count") == "0",
                      timeout=5.0, desc="undo")
            state = _read_state_file(state_path)
            require(state["status"] == "Your move", f"status after undo: {state['status']}")

            # Real mouse on "Play as Black": new game, flipped, engine moves first.
            click(*abs_xy(1028, 328))
            _wait_for(lambda: (_read_state_file(state_path) or {}).get("human") == "Black",
                      timeout=5.0, desc="play as black")
            _wait_for(lambda: ((_read_state_file(state_path) or {}).get("moves_count") == "1" and
                               (_read_state_file(state_path) or {}).get("thinking") == "0" and
                               (_read_state_file(state_path) or {}).get("status") == "Your move"),
                      timeout=10.0, desc="engine opening move")
            state = _read_state_file(state_path)
            require(state["flip"] == "1" and state["human"] == "Black",
                    f"flip/human wrong: {state}")
            board_moves = state["moves"].split()
            require(len(board_moves) == 1, f"expected one engine move: {board_moves}")

            # Real mouse on the flipped board: select e7, play e5.
            click(*square_xy("e7", flipped=True))
            _wait_for(lambda: (_read_state_file(state_path) or {}).get("selected") == "e7",
                      timeout=5.0, desc="e7 selected on flipped board")
            state = _read_state_file(state_path)
            require(state["legal"] == "e7e5,e7e6", f"flipped legal dots wrong: {state['legal']}")
            click(*square_xy("e5", flipped=True))
            _wait_for(lambda: (_read_state_file(state_path) or {}).get("moves_count") == "3",
                      timeout=10.0, desc="engine reply after e5")
            _wait_for(lambda: (_read_state_file(state_path) or {}).get("thinking") == "0",
                      timeout=5.0, desc="engine idle")

            # Close the window via the keyboard (Esc) and verify clean shutdown.
            subprocess.run([xdotool, "windowfocus", "--sync", win], env=env, timeout=5)
            subprocess.run([xdotool, "key", "--clearmodifiers", "Escape"], env=env, timeout=5)
            try:
                out, err = gui_proc.communicate(timeout=6)
            except subprocess.TimeoutExpired:
                raise TestFailure("GUI did not exit after Escape")
            require(gui_proc.returncode == 0,
                    f"GUI exit code {gui_proc.returncode} after Escape; stderr:\n{err}")
            require(not _live_pid(engine_pid), "engine child survived GUI exit")
            _wait_for(lambda: not _live_pid(engine_pid), timeout=2.0,
                      desc="engine process to disappear")
            gui_proc = None
        finally:
            if gui_proc is not None and gui_proc.poll() is None:
                try:
                    os.killpg(gui_proc.pid, signal.SIGTERM)
                except ProcessLookupError:
                    pass
                try:
                    gui_proc.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    try:
                        os.killpg(gui_proc.pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
                    gui_proc.wait(timeout=2)
            if xvfb_proc.poll() is None:
                xvfb_proc.terminate()
                try:
                    xvfb_proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    xvfb_proc.kill()
                    xvfb_proc.wait(timeout=2)


def test_sigterm_cleanup():
    """SIGTERM (e.g. from a session manager) also stops the engine child."""
    xvfb = tool_path("Xvfb")
    require(xvfb, "Xvfb is required")
    with tempfile.TemporaryDirectory(prefix="mc-gui-term-") as td:
        state_path = os.path.join(td, "state.txt")
        display_num = None
        for cand in range(140, 190):
            if not os.path.exists(f"/tmp/.X11-unix/X{cand}"):
                display_num = cand
                break
        require(display_num is not None, "no free X display number")
        display = f":{display_num}"
        env = os.environ.copy()
        env["DISPLAY"] = display
        xvfb_proc = subprocess.Popen(
            [xvfb, display, "-screen", "0", "1280x800x24", "-nolisten", "tcp"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True,
        )
        gui_proc = None
        try:
            _wait_for(lambda: os.path.exists(f"/tmp/.X11-unix/X{display_num}"),
                      timeout=5.0, desc="Xvfb socket")
            time.sleep(0.15)
            gui_proc = subprocess.Popen(
                [GUI, "--engine", ENGINE, "--movetime", "120", "--state-file", state_path],
                cwd=REPO, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                text=True, start_new_session=True,
            )
            _wait_for(lambda: (_read_state_file(state_path) or {}).get("engine_alive") == "1",
                      timeout=8.0, desc="engine ready")
            engine_pid = int(_read_state_file(state_path)["engine_pid"])
            require(_live_pid(engine_pid), "engine should be running")
            gui_proc.send_signal(signal.SIGTERM)
            try:
                _, err = gui_proc.communicate(timeout=6)
            except subprocess.TimeoutExpired:
                raise TestFailure("GUI did not exit after SIGTERM")
            require(gui_proc.returncode == 0, f"exit code {gui_proc.returncode}; stderr:\n{err}")
            _wait_for(lambda: not _live_pid(engine_pid), timeout=2.0,
                      desc="engine gone after SIGTERM")
            gui_proc = None
        finally:
            if gui_proc is not None and gui_proc.poll() is None:
                try:
                    os.killpg(gui_proc.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                gui_proc.wait(timeout=2)
            if xvfb_proc.poll() is None:
                xvfb_proc.terminate()
                try:
                    xvfb_proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    xvfb_proc.kill()
                    xvfb_proc.wait(timeout=2)


TESTS = [
    ("help and argument validation", test_help_and_argument_errors),
    ("smoke test and default engine discovery", test_smoke_and_default_engine_discovery),
    ("scripted click round trip, undo, flip, new game", test_scripted_click_roundtrip_undo_flip),
    ("play as black on flipped board with undo", test_play_as_black_flipped_board_and_undo),
    ("promotion overlay, cancel and piece choice", test_promotion_overlay_and_choice),
    ("checkmate demo, undo and new game", test_checkmate_demo_and_undo),
    ("PNG and PPM screenshots", test_screenshot_modes),
    ("missing engine handled gracefully", test_engine_missing_is_graceful),
    ("engine crash mid-search handled gracefully", test_engine_crash_midsearch_is_graceful),
    ("engine timeout handled gracefully", test_engine_timeout_is_graceful),
    ("real X11 mouse/keyboard clicks via xdotool", test_xdotool_real_clicks_and_clean_exit),
    ("SIGTERM cleans up the engine child", test_sigterm_cleanup),
]


def main():
    if not os.path.exists(GUI):
        print(f"GUI binary not found: {GUI} (run 'make gui' first)")
        return 1
    if not os.path.exists(ENGINE):
        print(f"engine binary not found: {ENGINE} (run 'make' first)")
        return 1
    if not tool_path("xvfb-run"):
        print("xvfb-run not found (install xvfb)")
        return 1
    passed = 0
    failed = 0
    start = time.time()
    for name, fn in TESTS:
        t0 = time.time()
        try:
            fn()
            passed += 1
            print(f"[PASS] {name} ({time.time() - t0:.2f}s)")
        except Exception as exc:  # noqa: BLE001 - test harness reports everything
            failed += 1
            print(f"[FAIL] {name}: {exc}")
            traceback.print_exc()
    print(f"\ngui_tests: {passed}/{len(TESTS)} passed, {failed} failed "
          f"({time.time() - start:.1f}s)")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
