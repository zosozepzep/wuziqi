"""Build a compact D4-symmetric static Renju opening book (C header/source) using Rapfi.

Expands the centre-first (H8) Renju opening tree (including all 26 classic Renju
openings and strong 1..6-ply continuations), evaluates each canonical D4 position
with Rapfi at high node depth, and emits sorted 64-bit hash entries for O(log N)
lookup in C with zero external runtime dependencies.
"""
import argparse
import collections
import json
import os
import re
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "tools"))
from game_record import Position  # noqa: E402
from generate_openings import family  # noqa: E402
from training.openings import from_rapfi  # noqa: E402

COURSE = {"center_first": True, "white_opening": "any"}
MOVE_RE = re.compile(r"^\s*(\d+),(\d+)\s*$")
MASK64 = (1 << 64) - 1


def mix64(val):
    val = (val + 0x9E3779B97F4A7C15) & MASK64
    val = ((val ^ (val >> 30)) * 0xBF58476D1CE4E5B9) & MASK64
    val = ((val ^ (val >> 27)) * 0x94D049BB133111EB) & MASK64
    return (val ^ (val >> 31)) & MASK64


def stone_key(row, col, side):
    idx = row * 15 + col
    return mix64(idx * 2 + side + 0x57355A51)


def d4_apply(t, row, col):
    r, c = row, (14 - col) if (t >= 4) else col
    for _ in range(t & 3):
        r, c = c, 14 - r
    return r, c


def d4_inv(t, row, col):
    r, c = row, col
    for _ in range((4 - (t & 3)) & 3):
        r, c = c, 14 - r
    if t >= 4:
        c = 14 - c
    return r, c


def board_hash_d4(moves, t):
    side_to_move = 1 + (len(moves) % 2)
    h = mix64(15) ^ mix64(0xB1AC0000 + side_to_move)
    for i, (r, c) in enumerate(moves):
        nr, nc = d4_apply(t, r, c)
        h ^= stone_key(nr, nc, 1 + (i % 2))
    return h


def canonical_key_and_t(moves):
    best_h = None
    best_t = 0
    for t in range(8):
        h = board_hash_d4(moves, t)
        if best_h is None or h < best_h:
            best_h = h
            best_t = t
    return best_h, best_t


class PersistentRapfiBook:
    def __init__(self, engine, nodes):
        self.engine = str(engine)
        self.nodes = int(nodes)
        self.proc = None
        self._start()

    def _start(self):
        self.close()
        self.proc = subprocess.Popen(
            [self.engine],
            cwd=os.path.dirname(self.engine),
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
            bufsize=1,
        )
        self.proc.stdin.write(
            f"START 15\nINFO rule 4\nINFO thread_num 1\nINFO max_memory 67108864\n"
            f"INFO max_node {self.nodes}\nINFO timeout_turn 20000\n"
            f"INFO timeout_match 100000000\nINFO time_left 100000000\n"
        )
        self.proc.stdin.flush()
        while True:
            line = self.proc.stdout.readline()
            if not line:
                raise RuntimeError("Rapfi exited during START")
            if line.strip() == "OK":
                break

    def best_move(self, moves):
        try:
            lines = ["RESTART", "BOARD"]
            n = len(moves)
            for idx, (row, col) in enumerate(moves):
                lines.append(f"{col},{row},{1 if idx % 2 == n % 2 else 2}")
            lines.append("DONE")
            self.proc.stdin.write("\n".join(lines) + "\n")
            self.proc.stdin.flush()
            while True:
                line = self.proc.stdout.readline()
                if not line:
                    self._start()
                    return None
                m = MOVE_RE.match(line.strip())
                if m:
                    return int(m.group(2)), int(m.group(1))  # (row, col)
        except Exception:
            self._start()
            return None

    def close(self):
        if self.proc is not None:
            try:
                self.proc.stdin.write("END\n")
                self.proc.stdin.flush()
            except Exception:
                pass
            try:
                self.proc.terminate()
                self.proc.wait(timeout=2)
            except Exception:
                pass
            self.proc = None


def build_tree_positions(excluded_families, max_positions=2200):
    """Build canonical Renju opening positions from H8 up to 6 plies."""
    positions = []  # list of (key, t, moves)
    seen_keys = set()

    def try_add(moves):
        pos = Position(15, "course2025", COURSE)
        try:
            for r, c in moves:
                if pos.result != "ongoing" or not pos.is_legal(r, c):
                    return False
                pos.play(r, c)
        except ValueError:
            return False
        if pos.result != "ongoing":
            return False
        if moves and family(moves, 15) in excluded_families:
            return False
        key, t = canonical_key_and_t(moves)
        if key in seen_keys:
            return False
        seen_keys.add(key)
        positions.append((key, t, list(moves)))
        return True

    # Ply 0: empty board -> H8
    try_add([])
    # Ply 1: H8 only
    try_add([(7, 7)])

    # Ply 2: H8 + all canonical 2nd moves within Chebyshev distance 3
    ply2 = []
    for r in range(4, 11):
        for c in range(4, 11):
            if (r, c) == (7, 7):
                continue
            ms = [(7, 7), (r, c)]
            if try_add(ms):
                ply2.append(ms)

    # Ply 3: All 26 classic Renju openings (H8 + H9/I9 + 3rd stone within dist 2 of H8)
    # plus strong natural 3rd moves for wider 2nd moves.
    ply3 = []
    for ms2 in ply2:
        r2, c2 = ms2[1]
        is_classic2 = max(abs(r2 - 7), abs(c2 - 7)) == 1
        rad = 2 if is_classic2 else 1
        for r in range(7 - rad, 7 + rad + 1):
            for c in range(7 - rad, 7 + rad + 1):
                if (r, c) in ms2:
                    continue
                ms3 = ms2 + [(r, c)]
                if try_add(ms3):
                    ply3.append((ms3, is_classic2))

    # Ply 4: For every classic 26 opening, cover all natural 4th moves within dist 2 of centre.
    ply4 = []
    for ms3, is_classic in ply3:
        if not is_classic:
            continue
        for r in range(5, 10):
            for c in range(5, 10):
                if (r, c) in ms3:
                    continue
                ms4 = ms3 + [(r, c)]
                if try_add(ms4):
                    ply4.append(ms4)
                if len(positions) >= max_positions:
                    break
            if len(positions) >= max_positions:
                break
        if len(positions) >= max_positions:
            break

    return positions, ply3, ply4


def evaluate_batch(engine, nodes, procs, items):
    """Evaluate a list of (key, t, moves) in parallel with persistent Rapfi workers."""
    results = {}
    lock = threading.Lock()
    idx = [0]
    t0 = time.time()

    def worker():
        rapfi = PersistentRapfiBook(engine, nodes)
        try:
            while True:
                with lock:
                    i = idx[0]
                    if i >= len(items):
                        return
                    idx[0] += 1
                    key, t, moves = items[i]
                if len(moves) == 0:
                    mv = (7, 7)
                else:
                    mv = rapfi.best_move(moves)
                if mv is not None:
                    # Verify legality under course rules before accepting.
                    pos = Position(15, "course2025", COURSE)
                    ok = True
                    for r, c in moves:
                        pos.play(r, c)
                    if not pos.is_legal(*mv):
                        ok = False
                    if ok:
                        cmv = d4_apply(t, mv[0], mv[1])
                        with lock:
                            results[key] = (cmv[0], cmv[1], moves, mv)
                with lock:
                    done = len(results)
                    if done % 250 == 0 and done > 0:
                        dt = time.time() - t0
                        print(f"[book] evaluated {done}/{len(items)} ({done/dt:.1f}/s, {dt:.1f}s)", flush=True)
        finally:
            rapfi.close()

    threads = [threading.Thread(target=worker, daemon=True) for _ in range(procs)]
    for th in threads:
        th.start()
    for th in threads:
        th.join()
    return results


def extract_corpus_positions(shard_paths, excluded_families, seen_keys, max_ply=10, min_count=2, limit=12000):
    """Extract high-frequency canonical D4 early positions (ply <= max_ply) from Rapfi self-play shards.

    Strictly excludes any position whose D4 family matches `excluded_families` (and excludes
    prefixes/extensions of excluded test openings only by exact canonical family check).
    """
    counts = collections.Counter()
    rep_moves = {}
    line_re = re.compile(r"15,Renju,([A-O0-9]*),([012]),([A-O]\d{1,2})\((-?\d+)\)")
    for path in sorted(map(str, shard_paths)):
        p = Path(path)
        if not p.exists():
            continue
        with open(p, encoding="ascii", errors="replace") as f:
            for line in f:
                m = line_re.fullmatch(line.strip())
                if not m:
                    continue
                ms_str = m.group(1)
                if not ms_str:
                    continue
                try:
                    moves = from_rapfi(ms_str)
                except ValueError:
                    continue
                if len(moves) < 2 or len(moves) > max_ply or moves[0] != (7, 7):
                    continue
                key, t = canonical_key_and_t(moves)
                if key in seen_keys:
                    continue
                counts[key] += 1
                if key not in rep_moves:
                    rep_moves[key] = (t, moves)

    out = []
    for key, cnt in counts.most_common():
        if cnt < min_count or len(out) >= limit:
            break
        t, moves = rep_moves[key]
        if family(moves, 15) in excluded_families:
            continue
        pos = Position(15, "course2025", COURSE)
        ok = True
        try:
            for r, c in moves:
                if pos.result != "ongoing" or not pos.is_legal(r, c):
                    ok = False
                    break
                pos.play(r, c)
        except ValueError:
            ok = False
        if not ok or pos.result != "ongoing":
            continue
        seen_keys.add(key)
        out.append((key, t, moves))
    return out


def write_c_book(entries, header_path, source_path, max_ply=10):
    entries = sorted(entries, key=lambda x: x[0])
    with open(header_path, "w", encoding="ascii", newline="\n") as h:
        h.write("/* Generated by training/build_book.py. Do not edit. */\n"
                "#ifndef GOMOKU_OPENING_BOOK_H\n"
                "#define GOMOKU_OPENING_BOOK_H\n"
                "#include \"gomoku/board.h\"\n"
                "#include \"gomoku/rules.h\"\n\n"
                "/* Lookup a canonical D4-symmetric Renju opening move (course2025, 15x15).\n"
                " * Returns 1 and writes *out_move when matched and legal; 0 otherwise. */\n"
                "int opening_book_lookup(const Board *board, Stone side, const RuleSet *rules, Move *out_move);\n"
                "int opening_book_size(void);\n\n"
                "#endif\n")
    with open(source_path, "w", encoding="ascii", newline="\n") as c:
        c.write("/* Generated by training/build_book.py. Do not edit. */\n"
                "#include \"opening_book.h\"\n"
                "#include <stdint.h>\n"
                "#include <string.h>\n\n"
                "typedef struct {\n"
                "    uint64_t key;\n"
                "    unsigned char row;\n"
                "    unsigned char col;\n"
                "} BookEntry;\n\n"
                f"static const BookEntry book_entries[{len(entries)}] = {{\n")
        for key, row, col in entries:
            c.write(f"    {{UINT64_C(0x{key:016x}), {row}, {col}}},\n")
        c.write("};\n\n"
                f"static const int book_count = {len(entries)};\n\n"
                "static uint64_t book_mix(uint64_t value)\n"
                "{\n"
                "    value += UINT64_C(0x9e3779b97f4a7c15);\n"
                "    value = (value ^ (value >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);\n"
                "    value = (value ^ (value >> 27)) * UINT64_C(0x94d049bb133111eb);\n"
                "    return value ^ (value >> 31);\n"
                "}\n\n"
                "static void d4_apply_pt(int t, int row, int col, int *out_r, int *out_c)\n"
                "{\n"
                "    int r = row, c = (t >= 4) ? (14 - col) : col;\n"
                "    int k;\n"
                "    for (k = 0; k < (t & 3); ++k) { int nr = c, nc = 14 - r; r = nr; c = nc; }\n"
                "    *out_r = r;\n"
                "    *out_c = c;\n"
                "}\n\n"
                "static void d4_inv_pt(int t, int row, int col, int *out_r, int *out_c)\n"
                "{\n"
                "    int r = row, c = col;\n"
                "    int k, rot = (4 - (t & 3)) & 3;\n"
                "    for (k = 0; k < rot; ++k) { int nr = c, nc = 14 - r; r = nr; c = nc; }\n"
                "    if (t >= 4) c = 14 - c;\n"
                "    *out_r = r;\n"
                "    *out_c = c;\n"
                "}\n\n"
                "int opening_book_size(void) { return book_count; }\n\n"
                "int opening_book_lookup(const Board *board, Stone side, const RuleSet *rules, Move *out_move)\n"
                "{\n"
                "    int t, best_t = 0, low, high;\n"
                "    uint64_t best_key = UINT64_C(0xffffffffffffffff);\n"
                "    uint64_t base_hash;\n"
                f"    if (!board || !rules || !out_move || board->size != 15 || board->move_count > {max_ply}) return 0;\n"
                "    if (!rules->name || strcmp(rules->name, \"course2025\") != 0) return 0;\n"
                "    base_hash = book_mix(UINT64_C(15)) ^ book_mix(UINT64_C(0xb1ac0000) + (uint64_t)side);\n"
                "    for (t = 0; t < 8; ++t) {\n"
                "        uint64_t h = base_hash;\n"
                "        int r, c;\n"
                "        for (r = 0; r < 15; ++r)\n"
                "            for (c = 0; c < 15; ++c) {\n"
                "                Stone st = board->cells[r][c];\n"
                "                if (st != STONE_EMPTY) {\n"
                "                    int nr, nc;\n"
                "                    d4_apply_pt(t, r, c, &nr, &nc);\n"
                "                    h ^= book_mix((uint64_t)(nr * 15 + nc) * UINT64_C(2) + (uint64_t)st + UINT64_C(0x57355a51));\n"
                "                }\n"
                "            }\n"
                "        if (t == 0 || h < best_key) { best_key = h; best_t = t; }\n"
                "    }\n"
                "    low = 0;\n"
                "    high = book_count - 1;\n"
                "    while (low <= high) {\n"
                "        int mid = low + (high - low) / 2;\n"
                "        if (book_entries[mid].key == best_key) {\n"
                "            Move mv;\n"
                "            d4_inv_pt(best_t, (int)book_entries[mid].row, (int)book_entries[mid].col, &mv.row, &mv.col);\n"
                "            if (board_contains(board, mv) && board_at(board, mv) == STONE_EMPTY &&\n"
                "                rules_is_legal(rules, board, mv, side)) {\n"
                "                *out_move = mv;\n"
                "                return 1;\n"
                "            }\n"
                "            return 0;\n"
                "        }\n"
                "        if (book_entries[mid].key < best_key) low = mid + 1;\n"
                "        else high = mid - 1;\n"
                "    }\n"
                "    return 0;\n"
                "}\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nodes", type=int, default=120000)
    parser.add_argument("--procs", type=int, default=8)
    parser.add_argument("--max-base", type=int, default=1000, help="ply 0..4 base positions")
    parser.add_argument("--extend-plies", type=int, default=2, help="follow principal continuations to ply 5..6")
    parser.add_argument("--max-ply", type=int, default=10, help="maximum stone count stored/looked up in book")
    parser.add_argument("--corpus", nargs="*", default=[], help="Rapfi selfplay shard files to mine high-frequency early positions")
    parser.add_argument("--corpus-limit", type=int, default=12000, help="max extra positions mined from corpus")
    parser.add_argument("--corpus-min-count", type=int, default=2, help="min occurrence count in corpus")
    parser.add_argument("--exclude", type=Path, action="append", default=[])
    parser.add_argument("--engine", default=str(ROOT / "enemy/rapfi/pbrain-rapfi-windows-avx512vnni.exe"))
    parser.add_argument("--out-prefix", default=str(ROOT / "src/ai/opening_book"))
    args = parser.parse_args()

    excluded = set()
    for p in args.exclude:
        if p.exists():
            for o in json.loads(p.read_text(encoding="utf-8"))["openings"]:
                excluded.add(family(o["moves"], 15))

    engine = Path(args.engine).resolve()
    t0 = time.time()
    base_positions, _, _ = build_tree_positions(excluded, max_positions=args.max_base)
    seen_keys = {k for k, _, _ in base_positions}
    corpus_positions = []
    if args.corpus:
        corpus_positions = extract_corpus_positions(
            args.corpus, excluded, seen_keys,
            max_ply=args.max_ply, min_count=args.corpus_min_count, limit=args.corpus_limit)
    print(f"[book] base ply 0..4={len(base_positions)}, corpus ply 2..{args.max_ply}={len(corpus_positions)}", flush=True)

    all_entries = {}
    frontier = base_positions + corpus_positions

    for step in range(args.extend_plies + 1):
        if not frontier:
            break
        res = evaluate_batch(engine, args.nodes, args.procs, frontier)
        next_frontier = []
        for key, (cr, cc, moves, mv) in res.items():
            all_entries[key] = (key, cr, cc)
            if step < args.extend_plies and len(moves) < args.max_ply:
                child = moves + [mv]
                pos = Position(15, "course2025", COURSE)
                ok = True
                for r, c in child:
                    if pos.result != "ongoing" or not pos.is_legal(r, c):
                        ok = False
                        break
                    pos.play(r, c)
                if ok and pos.result == "ongoing" and family(child, 15) not in excluded:
                    ckey, ct = canonical_key_and_t(child)
                    if ckey not in seen_keys:
                        seen_keys.add(ckey)
                        next_frontier.append((ckey, ct, child))
        print(f"[book] step {step} done: total_entries={len(all_entries)}, next_frontier={len(next_frontier)}", flush=True)
        frontier = next_frontier

    entries = list(all_entries.values())
    write_c_book(entries, args.out_prefix + ".h", args.out_prefix + ".c", max_ply=args.max_ply)
    print(json.dumps({"entries": len(entries), "max_ply": args.max_ply, "seconds": round(time.time() - t0, 1)}), flush=True)


if __name__ == "__main__":
    main()
