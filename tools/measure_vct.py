"""Measure the forcing search on positions where Rapfi found a forced win.

Step 1 (--locate): go through lost games move by move with Rapfi and record,
for each game, the first move of ours after which Rapfi reports a forced win,
plus balanced positions from the same games as a control set.
Step 2 (default): run the solver on both sets with several budgets.

A hit on the first set means the solver sees the opponent's win right after
our mistake; a hit on the control set is a false alarm.
"""
import argparse
import json
import os
import random
import re
import statistics
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ENGINE = str(ROOT / "enemy/rapfi/pbrain-rapfi-windows-avx2.exe")


def verdict(moves, nodes):
    """Rapfi's evaluation text for the side to move, or None when it gives no answer."""
    lines = ["START 15", "INFO rule 4", "INFO thread_num 1", f"INFO max_node {nodes}", "INFO timeout_turn 60000",
             "INFO timeout_match 100000000", "INFO time_left 100000000", "BOARD"]
    for index, (row, col) in enumerate(moves):
        lines.append(f"{col},{row},{1 if index % 2 == len(moves) % 2 else 2}")
    try:
        done = subprocess.run([ENGINE], input="\n".join(lines + ["DONE", "END"]) + "\n", capture_output=True,
                              text=True, cwd=os.path.dirname(ENGINE), timeout=30)
    except subprocess.TimeoutExpired:
        return None
    found = re.findall(r"Speed \S+ \| Depth \S+ \| Eval (\S+) \|", done.stdout)
    return found[-1] if found else None


def locate_game(game, nodes):
    moves = [[m["row"], m["col"]] for m in game["moves"]]
    result = {"game_id": game["game_id"], "forced": None, "balanced": []}
    for index, move in enumerate(game["moves"]):
        if move["source"] != "a":
            continue
        before = verdict(moves[:index], nodes)
        if before is None:
            continue
        if "M" not in before and abs(int(before)) <= 100 and len(result["balanced"]) < 1 and index >= 8:
            result["balanced"].append({"game_id": game["game_id"], "moves": moves[:index]})
        after = verdict(moves[:index + 1], nodes)
        if after is not None and after.startswith("+M") and not before.startswith("-M"):
            result["forced"] = {"game_id": game["game_id"], "before": moves[:index], "played": moves[index],
                                "rapfi_before": before, "mate_in": int(after[2:])}
            break
    return result


def locate(args):
    with open(args.games, encoding="utf-8") as stream:
        games = [g for g in map(json.loads, stream) if g["result"] == "b_win" and g["termination"] == "normal"]
    if args.limit:
        games = random.Random(args.seed).sample(games, min(args.limit, len(games)))
    with ThreadPoolExecutor(8) as pool:
        rows = list(pool.map(lambda game: locate_game(game, args.rapfi_nodes), games))
    data = {"source": args.games, "rapfi_nodes": args.rapfi_nodes, "games": len(games),
            "forced": [row["forced"] for row in rows if row["forced"]],
            "balanced": [item for row in rows for item in row["balanced"]]}
    Path(args.positions).write_text(json.dumps(data, indent=1) + "\n", encoding="utf-8")
    print(f"{len(games)} lost games: {len(data['forced'])} forced positions, {len(data['balanced'])} balanced")


def probe(executable, positions, depth, cap, nn=0):
    text = "".join(f"{len(moves)} " + " ".join(f"{r} {c}" for r, c in moves) + "\n" for moves in positions)
    done = subprocess.run([executable, str(depth), str(cap), str(nn)], input=text, capture_output=True, text=True,
                          timeout=3600)
    rows = [line.split() for line in done.stdout.splitlines()]
    if done.returncode or len(rows) != len(positions):
        raise RuntimeError(f"probe failed: {done.returncode} {done.stderr[:200]}")
    return [(status, int(nodes), int(length), int(ms)) for status, nodes, length, ms in rows]


def measure(args):
    data = json.loads(Path(args.positions).read_text(encoding="utf-8"))
    forced = [item["before"] + [item["played"]] for item in data["forced"]]
    balanced = [item["moves"] for item in data["balanced"]]
    print(f"forced positions {len(forced)}, balanced positions {len(balanced)}")
    report = []
    for depth in args.depths:
        for cap in args.caps:
            hits = probe(args.probe, forced, depth, cap, args.nn)
            alarms = probe(args.probe, balanced, depth, cap, args.nn)
            won = [row for row in hits if row[0] == "win"]
            row = {"depth": depth, "node_cap": cap,
                   "found": len(won), "found_rate": round(len(won) / len(forced), 3),
                   "unknown": sum(r[0] == "unknown" for r in hits),
                   "median_nodes_when_found": statistics.median(r[1] for r in won) if won else None,
                   "max_ms": max(r[3] for r in hits + alarms),
                   "median_ms": statistics.median(r[3] for r in hits + alarms),
                   "false_alarms": sum(r[0] == "win" for r in alarms),
                   "false_alarm_rate": round(sum(r[0] == "win" for r in alarms) / max(1, len(balanced)), 3)}
            report.append(row)
            print(json.dumps(row))
    if args.output:
        Path(args.output).write_text(json.dumps(report, indent=1) + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--positions", default=str(ROOT / "data/diagnostics/rapfi-forced-losses.json"))
    parser.add_argument("--locate", action="store_true")
    parser.add_argument("--games", default=str(ROOT / "experiments/results/rapfi-balanced-v07gen1/games.jsonl"))
    parser.add_argument("--rapfi-nodes", type=int, default=200000)
    parser.add_argument("--limit", type=int, default=0, help="with --locate: use a random sample of this many lost games")
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--probe", default=str(ROOT / "build/gomoku_vct_probe.exe"))
    parser.add_argument("--depths", type=int, nargs="+", default=[6, 8, 10])
    parser.add_argument("--caps", type=int, nargs="+", default=[2000, 10000, 50000])
    parser.add_argument("--nn", type=int, default=0, help="1 = order moves with the network")
    parser.add_argument("--output")
    args = parser.parse_args()
    locate(args) if args.locate else measure(args)


if __name__ == "__main__":
    main()
