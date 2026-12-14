"""Generate realistic mid-game Renju starting positions from our own engine's self-play.

Takes strictly held-out-free balanced openings, plays them forward with our engine
(fast fixed-node search) to a random mid-game ply in [min_ply, max_ply], filters
out already-decided mate blowouts, deduplicates across all 8 D4 symmetries, and
writes Rapfi position strings so Rapfi Multi-PV self-play can take over into P2/P3.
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
from engine_process import Engine  # noqa: E402
from game_record import Position  # noqa: E402
from generate_openings import family  # noqa: E402
from training.openings import COURSE, from_rapfi, to_rapfi  # noqa: E402

EVAL_RE = re.compile(r"Speed \S+ \| Depth \S+ \| Eval (\S+) \|")
MOVE_RE = re.compile(r"^\s*(\d+)\s*,\s*(\d+)\s*$")


class PersistentRapfiMover:
    """Lightweight timeout-safe persistent Rapfi Gomocup worker returning (row, col, eval_or_none, is_mate)."""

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
        self._send(
            f"START 15\nINFO rule 4\nINFO thread_num 1\nINFO max_memory 33554432\n"
            f"INFO max_node {self.nodes}\nINFO timeout_turn 10000\n"
            f"INFO timeout_match 100000000\nINFO time_left 100000000\n"
        )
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

    def choose_move(self, moves):
        try:
            lines = ["RESTART", "BOARD"]
            n = len(moves)
            for idx, (row, col) in enumerate(moves):
                lines.append(f"{col},{row},{1 if idx % 2 == n % 2 else 2}")
            lines.append("DONE")
            self._send("\n".join(lines) + "\n")
            last_eval_str = None
            deadline = time.monotonic() + self.timeout_s
            while True:
                line = self._readline(deadline)
                if line is None:
                    self._start()
                    return None
                s = line.strip()
                m_eval = EVAL_RE.search(s)
                if m_eval:
                    last_eval_str = m_eval.group(1)
                m_move = MOVE_RE.match(s)
                if m_move:
                    col, row = int(m_move.group(1)), int(m_move.group(2))
                    is_mate = bool(last_eval_str and "M" in last_eval_str)
                    ev = None
                    if last_eval_str and not is_mate:
                        try:
                            ev = int(last_eval_str)
                        except ValueError:
                            ev = None
                    return row, col, ev, is_mate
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


def load_excluded_families(json_paths, txt_paths):
    excluded = set()
    for p in json_paths:
        if p.exists():
            data = json.loads(p.read_text(encoding="utf-8"))
            for o in data.get("openings", []):
                excluded.add(family(o["moves"], 15))
    for p in txt_paths:
        if p.exists():
            for line in p.read_text(encoding="ascii").splitlines():
                s = line.strip()
                if s:
                    excluded.add(family(from_rapfi(s.upper()), 15))
    return excluded


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--openings", type=Path, required=True, help="source balanced openings .txt")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--engine", type=Path, default=ROOT / "build-avx512-pgo/gomoku.exe")
    parser.add_argument("--count", type=int, default=15000)
    parser.add_argument("--procs", type=int, default=16)
    parser.add_argument("--nodes", type=int, default=8000, help="fixed nodes per self-play move")
    parser.add_argument("--min-ply", type=int, default=16)
    parser.add_argument("--max-ply", type=int, default=44)
    parser.add_argument("--max-abs-score", type=int, default=8500,
                        help="skip positions where our engine already sees a forced mate / total collapse")
    parser.add_argument("--cross-rapfi-ratio", type=float, default=0.0,
                        help="fraction of games played as Stage-engine vs Rapfi cross-play for combat divergence")
    parser.add_argument("--rapfi-engine", type=Path,
                        default=ROOT / "enemy/rapfi/pbrain-rapfi-windows-avx512vnni.exe")
    parser.add_argument("--rapfi-nodes", type=int, default=4000,
                        help="Rapfi fixed nodes per move during cross-play")
    parser.add_argument("--rapfi-max-abs-eval", type=int, default=500,
                        help="skip cross-play positions where Rapfi sees |eval| > threshold or forced mate")
    parser.add_argument("--seed", type=int, default=202620)
    parser.add_argument("--exclude", type=Path, action="append", default=[])
    parser.add_argument("--exclude-txt", type=Path, action="append", default=[])
    args = parser.parse_args()

    raw_ops = [line.strip().upper() for line in args.openings.read_text(encoding="ascii").splitlines() if line.strip()]
    if not raw_ops:
        raise SystemExit("empty openings file")
    rng_main = random.Random(args.seed)
    rng_main.shuffle(raw_ops)

    excluded = load_excluded_families(args.exclude, args.exclude_txt)
    seen = set(excluded)
    lock = threading.Lock()
    results = []
    idx = [0]
    stats = {"played": 0, "selfplay_kept": 0, "cross_kept": 0,
             "short_end": 0, "score_filtered": 0, "dup_or_excl": 0, "errors": 0}
    stop_event = threading.Event()
    t0 = time.time()

    cmd = [
        str(args.engine.resolve()),
        "--mode", "protocol", "--size", "15", "--rules", "course2025",
        "--eval", "nn", "--modern-search", "1", "--threads", "1", "--tt-mb", "16",
        "--time-ms", "0", "--depth", "16", "--nodes", str(args.nodes),
        "--center-first", "1", "--white-opening", "any",
    ]
    use_rapfi = args.cross_rapfi_ratio > 0.0
    rapfi_path = args.rapfi_engine.resolve() if use_rapfi else None

    def worker(wid):
        rng = random.Random(args.seed * 97 + wid + 13)
        eng = None
        rapfi = None
        try:
            eng = Engine(cmd, str(ROOT), timeout_ms=10000)
            eng.detect()
            if use_rapfi:
                rapfi = PersistentRapfiMover(rapfi_path, args.rapfi_nodes)
            while not stop_event.is_set():
                with lock:
                    if len(results) >= args.count:
                        stop_event.set()
                        break
                    if idx[0] >= len(raw_ops):
                        break
                    op_str = raw_ops[idx[0]]
                    idx[0] += 1
                try:
                    op_moves = from_rapfi(op_str)
                    pos = Position(15, "course2025", COURSE)
                    eng.request("new")
                    ok = True
                    for r, c in op_moves:
                        pos.play(r, c)
                        resp, _ = eng.request(f"play {r + 1} {c + 1}")
                        if not resp.startswith("OK "):
                            ok = False
                            break
                    if not ok or pos.result != "ongoing":
                        continue
                    target_ply = rng.randint(args.min_ply, args.max_ply)
                    is_cross = use_rapfi and (rng.random() < args.cross_rapfi_ratio)
                    rapfi_side = rng.choice((1, 2)) if is_cross else 0
                    last_eng_score = 0
                    last_rapfi_eval = 0
                    saw_rapfi_mate = False
                    fallback_moves = None
                    while len(pos.moves) < target_ply and pos.result == "ongoing":
                        cur_side = 1 if len(pos.moves) % 2 == 0 else 2
                        if is_cross and cur_side == rapfi_side:
                            rm = rapfi.choose_move(pos.moves)
                            if rm is None:
                                ok = False
                                break
                            r, c, rev, is_mate = rm
                            if not pos.is_legal(r, c):
                                ok = False
                                break
                            pos.play(r, c)
                            resp, _ = eng.request(f"play {r + 1} {c + 1}")
                            if not resp.startswith("OK "):
                                ok = False
                                break
                            if is_mate:
                                saw_rapfi_mate = True
                                break
                            if rev is not None:
                                last_rapfi_eval = rev
                        else:
                            resp, _ = eng.request("genmove")
                            parts = resp.split()
                            if len(parts) != 5 or parts[0] != "MOVE":
                                ok = False
                                break
                            r, c = int(parts[2]) - 1, int(parts[3]) - 1
                            pos.play(r, c)
                            st = eng.stats()
                            last_eng_score = st.get("score", 0)
                            if abs(last_eng_score) >= 5000000:
                                break
                        # Snapshot the latest balanced combat state >= min_ply so if the game
                        # later collapses before target_ply, we still harvest the critical turning point.
                        if (pos.result == "ongoing" and len(pos.moves) >= args.min_ply
                                and not saw_rapfi_mate
                                and abs(last_eng_score) <= args.max_abs_score
                                and (not is_cross or abs(last_rapfi_eval) <= args.rapfi_max_abs_eval)):
                            fallback_moves = list(pos.moves)
                    with lock:
                        stats["played"] += 1
                    chosen_moves = None
                    if (ok and pos.result == "ongoing" and len(pos.moves) >= args.min_ply
                            and not saw_rapfi_mate
                            and abs(last_eng_score) <= args.max_abs_score
                            and (not is_cross or abs(last_rapfi_eval) <= args.rapfi_max_abs_eval)):
                        chosen_moves = pos.moves
                    elif ok and fallback_moves is not None:
                        chosen_moves = fallback_moves
                    if chosen_moves is None:
                        with lock:
                            if not ok or len(pos.moves) < args.min_ply:
                                stats["short_end"] += 1
                            else:
                                stats["score_filtered"] += 1
                        continue
                    fam = family(chosen_moves, 15)
                    with lock:
                        if fam in seen:
                            stats["dup_or_excl"] += 1
                            continue
                        seen.add(fam)
                        results.append(to_rapfi(chosen_moves))
                        if is_cross:
                            stats["cross_kept"] += 1
                        else:
                            stats["selfplay_kept"] += 1
                        n = len(results)
                        if n >= args.count:
                            stop_event.set()
                        elif n % 1000 == 0:
                            dt = time.time() - t0
                            print(f"[midgame] {n}/{args.count} (self={stats['selfplay_kept']} "
                                  f"cross={stats['cross_kept']}) played={stats['played']} "
                                  f"rate={n/max(1e-3,dt):.1f}/s dt={dt:.1f}s", flush=True)
                except Exception:
                    with lock:
                        stats["errors"] += 1
                    try:
                        eng.close()
                    except Exception:
                        pass
                    eng = Engine(cmd, str(ROOT), timeout_ms=10000)
                    eng.detect()
                    if use_rapfi:
                        try:
                            rapfi.close()
                        except Exception:
                            pass
                        rapfi = PersistentRapfiMover(rapfi_path, args.rapfi_nodes)
        finally:
            if eng is not None:
                eng.close()
            if rapfi is not None:
                rapfi.close()

    threads = [threading.Thread(target=worker, args=(i,), daemon=True) for i in range(args.procs)]
    for th in threads:
        th.start()
    for th in threads:
        th.join()

    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text("\n".join(results) + "\n", encoding="ascii")
    dt = time.time() - t0
    summary = {
        "count": len(results),
        "seconds": round(dt, 1),
        **stats,
    }
    print(json.dumps(summary), flush=True)


if __name__ == "__main__":
    main()
