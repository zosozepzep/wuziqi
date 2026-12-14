"""Generate balanced, centre-first (H8) Renju openings via persistent Rapfi workers.

Excludes held-out evaluation opening families (including all 8 D4 symmetries)
and balances black-favouring vs white-favouring openings so downstream self-play
produces near-50/50 black/white outcomes without low-quality lopsided games.
"""
import argparse
import json
import os
import queue
import random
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
EVAL_RE = re.compile(r"Speed \S+ \| Depth \S+ \| Eval (\S+) \|")
MOVE_RE = re.compile(r"^\s*(\d+),(\d+)\s*$")


def to_rapfi(moves):
    return "".join(f"{chr(ord('A') + col)}{row + 1}" for row, col in moves)


def parse_black_eval(text, stones):
    if "M" in text:
        return None
    try:
        val = int(text)
    except ValueError:
        return None
    return val if stones % 2 == 0 else -val


class PersistentRapfi:
    """One persistent Rapfi Gomocup worker evaluating positions over stdin/stdout (timeout-safe)."""

    def __init__(self, engine, nodes, timeout_s=15.0):
        self.engine = str(engine)
        self.nodes = int(nodes)
        self.timeout_s = float(timeout_s)
        self.proc = None
        self._q = None
        self._start()

    def _reader(self, proc, q):
        try:
            for line in proc.stdout:
                q.put(line)
        except Exception:
            pass
        finally:
            q.put(None)

    def _readline(self, deadline):
        rem = deadline - time.monotonic()
        if rem <= 0:
            raise TimeoutError("Rapfi stdout timed out")
        try:
            return self._q.get(timeout=rem)
        except queue.Empty:
            raise TimeoutError("Rapfi stdout timed out")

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
        self._q = queue.Queue()
        threading.Thread(target=self._reader, args=(self.proc, self._q), daemon=True).start()
        self._send(f"START 15\nINFO rule 4\nINFO thread_num 1\nINFO max_memory 33554432\n"
                   f"INFO max_node {self.nodes}\nINFO timeout_turn 10000\n"
                   f"INFO timeout_match 100000000\nINFO time_left 100000000\n")
        deadline = time.monotonic() + self.timeout_s
        while True:
            line = self._readline(deadline)
            if line is None:
                raise RuntimeError("Rapfi exited during START")
            if line.strip() == "OK":
                break

    def _send(self, text):
        self.proc.stdin.write(text)
        self.proc.stdin.flush()

    def evaluate(self, moves):
        try:
            lines = ["RESTART", "BOARD"]
            n = len(moves)
            for idx, (row, col) in enumerate(moves):
                lines.append(f"{col},{row},{1 if idx % 2 == n % 2 else 2}")
            lines.append("DONE")
            self._send("\n".join(lines) + "\n")
            last_eval = None
            deadline = time.monotonic() + self.timeout_s
            while True:
                line = self._readline(deadline)
                if line is None:
                    self._start()
                    return None
                s = line.strip()
                m_eval = EVAL_RE.search(s)
                if m_eval:
                    last_eval = m_eval.group(1)
                if MOVE_RE.match(s):
                    return parse_black_eval(last_eval, n) if last_eval is not None else None
        except Exception:
            try:
                self._start()
            except Exception:
                pass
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


def random_candidate(rng, lengths=(3, 4, 5, 6), weights=(20, 35, 25, 20), radius_mode="default"):
    pos = Position(15, "course2025", COURSE)
    pos.play(7, 7)
    if radius_mode == "early-balanced":
        # 重点覆盖切比雪夫距离 2..3 的自然分散开局，兼顾近距(dist 2)与稍宽(dist 4)变化
        u = rng.random()
        if u < 0.20:
            r_lo, r_hi = 5, 10   # dist <= 2
        elif u < 0.85:
            r_lo, r_hi = 4, 11   # dist <= 3
        else:
            r_lo, r_hi = 3, 12   # dist <= 4
    else:
        # 混合 3..6 手近距天元开局（覆盖经典 26 定式及自然变化）
        r_lo, r_hi = (4, 11) if rng.random() < 0.75 else (3, 12)
    length = rng.choices(lengths, weights=weights, k=1)[0]
    while len(pos.moves) < length and pos.result == "ongoing":
        r, c = rng.randrange(r_lo, r_hi), rng.randrange(r_lo, r_hi)
        if pos.is_legal(r, c):
            pos.play(r, c)
    if pos.result != "ongoing":
        return None
    return pos.moves


def extract_record_candidates(paths, per_game, seed):
    rng = random.Random(seed)
    out = []
    for path in sorted(map(str, paths)):
        p = Path(path)
        if not p.exists():
            continue
        with open(p, encoding="utf-8") as f:
            for line in f:
                game = json.loads(line)
                if game.get("rules") != "course2025":
                    continue
                moves = [(m["row"], m["col"]) for m in game["moves"]]
                if not moves or moves[0] != (7, 7) or len(moves) < 14:
                    continue
                upper = min(len(moves) - 5, 34)
                if upper <= 6:
                    continue
                lengths = list(range(6, upper + 1))
                for length in rng.sample(lengths, min(per_game, len(lengths))):
                    out.append(moves[:length])
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--count", type=int, required=True)
    parser.add_argument("--seed", type=int, default=2026)
    parser.add_argument("--procs", type=int, default=16)
    parser.add_argument("--nodes", type=int, default=4000)
    parser.add_argument("--min-eval", type=int, default=-140, help="min black eval")
    parser.add_argument("--max-eval", type=int, default=100, help="max black eval")
    parser.add_argument("--white-ratio", type=float, default=0.5, help="fraction of openings with black_eval <= 0")
    parser.add_argument("--lengths", default="3,4,5,6", help="comma-separated opening lengths")
    parser.add_argument("--weights", default="20,35,25,20", help="comma-separated weights matching --lengths")
    parser.add_argument("--radius-mode", choices=("default", "early-balanced"), default="default")
    parser.add_argument("--exclude", type=Path, action="append", default=[])
    parser.add_argument("--exclude-txt", type=Path, action="append", default=[],
                        help="Rapfi opening .txt files whose D4 families should also be excluded")
    parser.add_argument("--records", nargs="*", default=[])
    parser.add_argument("--per-game", type=int, default=6)
    parser.add_argument("--engine", default=str(ROOT / "enemy/rapfi/pbrain-rapfi-windows-avx512vnni.exe"))
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()

    lengths = tuple(int(x) for x in args.lengths.split(",") if x.strip())
    weights = tuple(float(x) for x in args.weights.split(",") if x.strip())
    if len(lengths) != len(weights) or not lengths:
        raise ValueError("--lengths and --weights must have the same non-zero length")

    engine = Path(args.engine).resolve()
    excluded = set()
    for path in args.exclude:
        if path.exists():
            for o in json.loads(path.read_text(encoding="utf-8"))["openings"]:
                excluded.add(family(o["moves"], 15))
    for path in args.exclude_txt:
        if path.exists():
            for line in path.read_text(encoding="ascii").splitlines():
                s = line.strip()
                if s:
                    excluded.add(family(from_rapfi(s.upper()), 15))

    t0 = time.time()
    rec_cands = extract_record_candidates(args.records, args.per_game, args.seed)
    target_white = int(round(args.count * args.white_ratio))  # black_eval in [min_eval, 0]
    target_black = args.count - target_white                  # black_eval in (0, max_eval]

    lock = threading.Lock()
    seen = set(excluded)
    bucket_white = []
    bucket_black = []
    rec_idx = [0]
    stats = {"tried": 0, "eval_none": 0, "from_records": 0}
    stop_event = threading.Event()

    def next_candidate(rng):
        with lock:
            while rec_idx[0] < len(rec_cands):
                moves = rec_cands[rec_idx[0]]
                rec_idx[0] += 1
                fam = family(moves, 15)
                if fam not in seen:
                    seen.add(fam)
                    return moves, True
        for _ in range(50):
            moves = random_candidate(rng, lengths=lengths, weights=weights, radius_mode=args.radius_mode)
            if moves is None:
                continue
            fam = family(moves, 15)
            with lock:
                if fam not in seen:
                    seen.add(fam)
                    return moves, False
        return None, False

    def worker(wid):
        rng = random.Random(args.seed * 1000 + wid + 17)
        rapfi = PersistentRapfi(engine, args.nodes)
        try:
            while not stop_event.is_set():
                moves, is_rec = next_candidate(rng)
                if moves is None:
                    continue
                ev = rapfi.evaluate(moves)
                with lock:
                    stats["tried"] += 1
                    if ev is None:
                        stats["eval_none"] += 1
                        continue
                    lo = args.min_eval - (60 if is_rec else 0)
                    hi = args.max_eval + (60 if is_rec else 0)
                    if lo <= ev <= 0 and len(bucket_white) < target_white:
                        bucket_white.append((to_rapfi(moves), ev))
                        if is_rec:
                            stats["from_records"] += 1
                    elif 0 < ev <= hi and len(bucket_black) < target_black:
                        bucket_black.append((to_rapfi(moves), ev))
                        if is_rec:
                            stats["from_records"] += 1
                    total = len(bucket_white) + len(bucket_black)
                    if total >= args.count:
                        stop_event.set()
                    elif stats["tried"] % 5000 == 0:
                        dt = time.time() - t0
                        print(f"[progress] {total}/{args.count} (W:{len(bucket_white)}/{target_white} "
                              f"B:{len(bucket_black)}/{target_black}) tried={stats['tried']} "
                              f"rate={stats['tried']/dt:.0f}/s dt={dt:.1f}s", flush=True)
        finally:
            rapfi.close()

    threads = [threading.Thread(target=worker, args=(i,), daemon=True) for i in range(args.procs)]
    for th in threads:
        th.start()
    for th in threads:
        th.join()

    combined = bucket_white + bucket_black
    random.Random(args.seed).shuffle(combined)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text("\n".join(item[0] for item in combined) + "\n", encoding="ascii")
    evals = [item[1] for item in combined]
    dt = time.time() - t0
    summary = {
        "count": len(combined),
        "white_fav": len(bucket_white),
        "black_fav": len(bucket_black),
        "from_records": stats["from_records"],
        "tried": stats["tried"],
        "eval_none": stats["eval_none"],
        "mean_black_eval": round(sum(evals) / max(1, len(evals)), 2),
        "seconds": round(dt, 1),
    }
    print(json.dumps(summary), flush=True)


if __name__ == "__main__":
    main()
