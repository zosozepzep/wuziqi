"""Generate realistic mid-game Renju starting positions from our own engine's self-play.

Takes strictly held-out-free balanced openings, plays them forward with our engine
(fast fixed-node search) to a random mid-game ply in [min_ply, max_ply], filters
out already-decided mate blowouts, deduplicates across all 8 D4 symmetries, and
writes Rapfi position strings so Rapfi Multi-PV self-play can take over into P2/P3.
"""
import argparse
import json
import random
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
    stats = {"played": 0, "short_end": 0, "score_filtered": 0, "dup_or_excl": 0, "errors": 0}
    stop_event = threading.Event()
    t0 = time.time()

    cmd = [
        str(args.engine.resolve()),
        "--mode", "protocol", "--size", "15", "--rules", "course2025",
        "--eval", "nn", "--modern-search", "1", "--threads", "1", "--tt-mb", "16",
        "--time-ms", "0", "--depth", "16", "--nodes", str(args.nodes),
        "--center-first", "1", "--white-opening", "any",
    ]

    def worker(wid):
        rng = random.Random(args.seed * 97 + wid + 13)
        eng = None
        try:
            eng = Engine(cmd, str(ROOT), timeout_ms=10000)
            eng.detect()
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
                    last_score = 0
                    while len(pos.moves) < target_ply and pos.result == "ongoing":
                        resp, _ = eng.request("genmove")
                        parts = resp.split()
                        if len(parts) != 5 or parts[0] != "MOVE":
                            ok = False
                            break
                        r, c = int(parts[2]) - 1, int(parts[3]) - 1
                        pos.play(r, c)
                        st = eng.stats()
                        last_score = st.get("score", 0)
                        if abs(last_score) >= 5000000:
                            break
                    with lock:
                        stats["played"] += 1
                    if not ok or pos.result != "ongoing" or len(pos.moves) < args.min_ply:
                        with lock:
                            stats["short_end"] += 1
                        continue
                    if abs(last_score) > args.max_abs_score:
                        with lock:
                            stats["score_filtered"] += 1
                        continue
                    fam = family(pos.moves, 15)
                    with lock:
                        if fam in seen:
                            stats["dup_or_excl"] += 1
                            continue
                        seen.add(fam)
                        results.append(to_rapfi(pos.moves))
                        n = len(results)
                        if n >= args.count:
                            stop_event.set()
                        elif n % 1000 == 0:
                            dt = time.time() - t0
                            print(f"[midgame] {n}/{args.count} played={stats['played']} "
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
        finally:
            if eng is not None:
                eng.close()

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
