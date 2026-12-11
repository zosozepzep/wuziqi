"""Fast multi-process Pentanomial SPRT (Sequential Probability Ratio Test) runner
for rigorous single-feature Elo calibration (Fishtest-style paired games).

Zero third-party dependencies. Uses paired color-swapped openings so opening bias
cancels out and variance drops ~35% compared to unpaired binomial SPRT.

Usage example:
  python tools/sprt.py --a build-sprt/gomoku.exe --b build-sprt-base/gomoku.exe \
      --openings data/openings/course-balanced-v08.json data/openings/course-balanced-v07.json \
      --time-ms 80 --threads 1 --tt-mb 32 --jobs 8 --elo0 0 --elo1 20 --max-pairs 200
"""
import argparse
import json
import math
import random
import sys
import time
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
from engine_process import Engine, EngineError  # noqa: E402
from game_record import Position, load_openings  # noqa: E402
from generate_openings import family  # noqa: E402

COURSE_OPTS = {"center_first": True, "white_opening": "any"}


def parse_rapfi_line(text):
    import re
    return [(int(m[2]) - 1, ord(m[1].upper()) - ord("A")) for m in re.finditer(r"([A-Oa-o])(\d{1,2})", text)]


def elo_to_score(elo):
    return 1.0 / (1.0 + 10.0 ** (-elo / 400.0))


def score_to_elo(score):
    s = min(max(score, 1e-6), 1.0 - 1e-6)
    return -400.0 * math.log10(1.0 / s - 1.0)


def pentanomial_llr(counts, elo0, elo1):
    """Fishtest-style pentanomial LLR over paired outcomes [LL, LD, WL/DD, WD, WW].
    Under draw_white_wins=True only LL(0.0), WL(0.5), WW(1.0) occur (indices 0, 2, 4),
    which is handled identically and cleanly by the general 5-bucket MLE formula."""
    n = sum(counts)
    if n < 2:
        return 0.0, 0.5, 0.0, 0.0
    # Regularize lightly (0.5 pseudocount across active buckets) to avoid zero-variance collapse early
    probs = [(c + 0.25) / (n + 1.25) for c in counts]
    xs = (0.0, 0.25, 0.5, 0.75, 1.0)
    mu = sum(x * p for x, p in zip(xs, probs))
    var = sum(((x - mu) ** 2) * p for x, p in zip(xs, probs))
    if var <= 1e-9:
        return 0.0, mu, 0.0, 0.0
    mu0 = elo_to_score(elo0)
    mu1 = elo_to_score(elo1)
    # Normal-approximation log-likelihood ratio for paired mean score (standard Fishtest/Cutechess form)
    # Exact asymptotic equivalence to pentanomial GSPRT for small Elo differences:
    # LLR = N * ((mu - mu0)^2 - (mu - mu1)^2) / (2 * var)
    llr = n * (((mu - mu0) ** 2) - ((mu - mu1) ** 2)) / (2.0 * var)
    raw_mu = sum(x * c for x, c in zip(xs, counts)) / n
    se = math.sqrt(var / n)
    elo = score_to_elo(raw_mu)
    elo_err = (score_to_elo(min(0.9999, raw_mu + 1.96 * se)) - score_to_elo(max(0.0001, raw_mu - 1.96 * se))) / 2.0
    return llr, raw_mu, elo, elo_err


def play_one(exe_a, exe_b, opening_moves, a_is_black, time_ms, threads, tt_mb, draw_white_wins):
    pos = Position(15, "course2025", COURSE_OPTS)
    cmd_base = ["--mode", "protocol", "--size", "15", "--rules", "course2025",
                "--eval", "nn", "--modern-search", "1",
                "--threads", str(threads), "--tt-mb", str(tt_mb),
                "--time-ms", str(time_ms), "--depth", "32", "--nodes", "0",
                "--center-first", "1", "--white-opening", "any"]
    hard_ms = max(2000, time_ms * 5 + 1000)
    engines = {}
    stats_acc = {"a": [0, 0, 0, 0], "b": [0, 0, 0, 0]}  # [depth_sum, moves, nodes_sum, ms_sum]
    try:
        engines["a"] = Engine([str(exe_a)] + cmd_base, str(ROOT), hard_ms)
        engines["b"] = Engine([str(exe_b)] + cmd_base, str(ROOT), hard_ms)
        engines["a"].detect()
        engines["b"].detect()
        for r, c in opening_moves:
            pos.play(r, c)
            for k in ("a", "b"):
                engines[k].request(f"play {r + 1} {c + 1}")
        black = "a" if a_is_black else "b"
        white = "b" if a_is_black else "a"
        while pos.result == "ongoing" and len(pos.moves) < 225:
            key = black if pos.side == 1 else white
            other = "b" if key == "a" else "a"
            resp, _ = engines[key].request("genmove")
            fields = resp.split()
            if fields == ["ERROR", "no_legal_move"]:
                return (1.0 if other == "a" else 0.0), stats_acc, "no_legal_move"
            if len(fields) != 5 or fields[0] != "MOVE":
                return (1.0 if other == "a" else 0.0), stats_acc, f"bad_resp:{resp}"
            r, c = int(fields[2]) - 1, int(fields[3]) - 1
            pos.play(r, c)
            st = engines[key].stats()
            if st.get("nodes", 0) > 0 and st.get("elapsed_ms", 0) > 0:
                stats_acc[key][0] += st.get("depth", 0)
                stats_acc[key][1] += 1
                stats_acc[key][2] += st["nodes"]
                stats_acc[key][3] += st["elapsed_ms"]
            if pos.rules == "course2025" and pos.board_reason in ("overline", "double_four", "double_three"):
                return (1.0 if other == "a" else 0.0), stats_acc, f"foul:{pos.board_reason}"
            if pos.result == "ongoing":
                engines[other].request(f"play {r + 1} {c + 1}")
        if pos.result == "draw":
            if draw_white_wins:
                return (1.0 if white == "a" else 0.0), stats_acc, "normal"
            return 0.5, stats_acc, "normal"
        winner = black if pos.result == "black_win" else white
        return (1.0 if winner == "a" else 0.0), stats_acc, "normal"
    except EngineError as exc:
        return 0.5, stats_acc, f"err:{exc.reason}"
    finally:
        for eng in engines.values():
            try:
                eng.close()
            except Exception:
                pass


def play_pair(args_tuple):
    exe_a, exe_b, opening_moves, time_ms, threads, tt_mb, draw_white_wins = args_tuple
    s1, st1, t1 = play_one(exe_a, exe_b, opening_moves, True, time_ms, threads, tt_mb, draw_white_wins)
    s2, st2, t2 = play_one(exe_a, exe_b, opening_moves, False, time_ms, threads, tt_mb, draw_white_wins)
    merged = {}
    for k in ("a", "b"):
        merged[k] = [st1[k][i] + st2[k][i] for i in range(4)]
    return s1, s2, merged, (t1, t2)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--a", required=True, help="candidate executable")
    parser.add_argument("--b", required=True, help="baseline executable")
    parser.add_argument("--openings", nargs="+", required=True)
    parser.add_argument("--time-ms", type=int, default=80)
    parser.add_argument("--threads", type=int, default=1)
    parser.add_argument("--tt-mb", type=int, default=32)
    parser.add_argument("--jobs", type=int, default=8)
    parser.add_argument("--elo0", type=float, default=0.0)
    parser.add_argument("--elo1", type=float, default=20.0)
    parser.add_argument("--alpha", type=float, default=0.05)
    parser.add_argument("--beta", type=float, default=0.05)
    parser.add_argument("--max-pairs", type=int, default=200)
    parser.add_argument("--offset", type=int, default=0, help="skip first N lines in .txt opening files")
    parser.add_argument("--seed", type=int, default=202612)
    parser.add_argument("--out", default="", help="optional json summary path")
    args = parser.parse_args()

    exe_a = Path(args.a).resolve()
    exe_b = Path(args.b).resolve()
    if not exe_a.is_file() or not exe_b.is_file():
        sys.exit(f"missing executable: a={exe_a} b={exe_b}")

    pool_openings = []
    seen_fam = set()
    for op_path in args.openings:
        p = Path(op_path).resolve()
        if p.suffix.lower() == ".txt":
            for line in p.read_text(encoding="ascii").splitlines()[args.offset:]:
                s = line.strip()
                if not s:
                    continue
                moves = parse_rapfi_line(s)
                if not moves:
                    continue
                fam = family(moves, 15)
                if fam not in seen_fam:
                    seen_fam.add(fam)
                    pool_openings.append(moves)
                    if len(pool_openings) >= max(args.max_pairs * 2, 600):
                        break
        else:
            for o in load_openings(p, 15, "course2025", COURSE_OPTS):
                if o["family"] not in seen_fam:
                    seen_fam.add(o["family"])
                    pool_openings.append(o["moves"])
    rng = random.Random(args.seed)
    rng.shuffle(pool_openings)
    print(f"[SPRT] pool={len(pool_openings)} unique openings | {args.time_ms}ms {args.threads}t tt={args.tt_mb}MB jobs={args.jobs} | "
          f"H0={args.elo0:+.1f} H1={args.elo1:+.1f} max_pairs={args.max_pairs}", flush=True)

    lower = math.log(args.beta / (1.0 - args.alpha))
    upper = math.log((1.0 - args.beta) / args.alpha)
    counts = [0, 0, 0, 0, 0]  # LL, LD, WL/DD, WD, WW
    wins_a = wins_b = draws = errs = 0
    a_blk = a_wht = 0
    tot_stats = {"a": [0, 0, 0, 0], "b": [0, 0, 0, 0]}
    t0 = time.time()
    verdict = "INCONCLUSIVE"

    scheduled = [pool_openings[i % len(pool_openings)] for i in range(args.max_pairs)]
    with ThreadPoolExecutor(max_workers=args.jobs) as executor:
        it = iter(scheduled)
        inflight = set()
        for _ in range(min(args.jobs, args.max_pairs)):
            m = next(it, None)
            if m is not None:
                inflight.add(executor.submit(play_pair, (exe_a, exe_b, m, args.time_ms, args.threads, args.tt_mb, True)))

        done_pairs = 0
        while inflight:
            for fut in as_completed(list(inflight)):
                inflight.remove(fut)
                s1, s2, st, terms = fut.result()
                done_pairs += 1
                if terms[0].startswith(("err:", "bad_resp:")) or terms[1].startswith(("err:", "bad_resp:")):
                    errs += 1
                if s1 == 1.0:
                    wins_a += 1; a_blk += 1
                elif s1 == 0.0:
                    wins_b += 1
                else:
                    draws += 1
                if s2 == 1.0:
                    wins_a += 1; a_wht += 1
                elif s2 == 0.0:
                    wins_b += 1
                else:
                    draws += 1
                bucket = int(round((s1 + s2) * 2))  # 0->LL, 1->LD, 2->WL/DD, 3->WD, 4->WW
                counts[bucket] += 1
                for k in ("a", "b"):
                    for idx in range(4):
                        tot_stats[k][idx] += st[k][idx]

                llr, mu, elo, elo_err = pentanomial_llr(counts, args.elo0, args.elo1)
                dt = time.time() - t0
                if done_pairs % 4 == 0 or llr >= upper or llr <= lower or done_pairs == args.max_pairs:
                    da = tot_stats["a"][0] / max(1, tot_stats["a"][1])
                    db = tot_stats["b"][0] / max(1, tot_stats["b"][1])
                    na = tot_stats["a"][2] / max(1e-3, tot_stats["a"][3] / 1000.0) / 1000.0
                    nb = tot_stats["b"][2] / max(1e-3, tot_stats["b"][3] / 1000.0) / 1000.0
                    print(f"[SPRT] pairs={done_pairs:3d} ({done_pairs*2:3d}g) A:{wins_a}-{wins_b} "
                          f"(WW={counts[4]} WL={counts[2]} LL={counts[0]}) "
                          f"score={mu*100:5.1f}% elo={elo:+5.1f}±{elo_err:4.1f} "
                          f"LLR={llr:+5.2f} [{lower:.2f},{upper:.2f}] "
                          f"d={da:.2f}/{db:.2f} nps={na:.0f}k/{nb:.0f}k err={errs} t={dt:.0f}s", flush=True)

                if llr >= upper:
                    verdict = "H1_ACCEPTED"
                    break
                if llr <= lower:
                    verdict = "H0_REJECTED"
                    break
                nxt = next(it, None)
                if nxt is not None:
                    inflight.add(executor.submit(play_pair, (exe_a, exe_b, nxt, args.time_ms, args.threads, args.tt_mb, True)))
            if verdict != "INCONCLUSIVE":
                for f in inflight:
                    f.cancel()
                break

    llr, mu, elo, elo_err = pentanomial_llr(counts, args.elo0, args.elo1)
    da = tot_stats["a"][0] / max(1, tot_stats["a"][1])
    db = tot_stats["b"][0] / max(1, tot_stats["b"][1])
    na = tot_stats["a"][2] / max(1e-3, tot_stats["a"][3] / 1000.0) / 1000.0
    nb = tot_stats["b"][2] / max(1e-3, tot_stats["b"][3] / 1000.0) / 1000.0
    summary = {
        "verdict": verdict,
        "pairs": done_pairs,
        "games": done_pairs * 2,
        "a_win": wins_a,
        "b_win": wins_b,
        "draw": draws,
        "a_black_win": a_blk,
        "a_white_win": a_wht,
        "pentanomial": {"LL": counts[0], "LD": counts[1], "WL_DD": counts[2], "WD": counts[3], "WW": counts[4]},
        "score_rate": round(mu, 4),
        "elo": round(elo, 2),
        "elo_95_err": round(elo_err, 2),
        "llr": round(llr, 3),
        "bounds": [round(lower, 3), round(upper, 3)],
        "a_avg_depth": round(da, 2),
        "b_avg_depth": round(db, 2),
        "a_nps_k": round(na, 1),
        "b_nps_k": round(nb, 1),
        "errors": errs,
        "seconds": round(time.time() - t0, 1),
    }
    print("[SPRT] FINAL:", json.dumps(summary), flush=True)
    if args.out:
        out_p = Path(args.out)
        out_p.parent.mkdir(parents=True, exist_ok=True)
        out_p.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
