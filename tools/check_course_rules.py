"""Compare the independent Python referee with C rules, with reproducible inputs."""
import argparse
from collections import Counter
import hashlib
import itertools
import json
from pathlib import Path
import random
import subprocess
import sys
import time

from course_referee import CourseReferee, options as course_options

ROOT = Path(__file__).resolve().parents[1]


def coordinate(text):
    return int(text[1:]) - 1, ord(text[0]) - ord("A")


def transform(point, symmetry):
    row, col = point
    if symmetry >= 4:
        col = 14 - col
    for _ in range(symmetry % 4):
        row, col = col, 14 - row
    return row, col


def fixture_cases(path):
    for case in json.loads(path.read_text(encoding="utf-8"))["cases"]:
        for symmetry in range(8):
            board = [[0] * 15 for _ in range(15)]
            for name, side in (("black", 1), ("white", 2)):
                for text in case[name].split():
                    row, col = transform(coordinate(text), symmetry)
                    if board[row][col]:
                        raise ValueError("duplicate fixture stone")
                    board[row][col] = side
            point = transform(coordinate(case["move"]), symmetry)
            yield {"id": f"{case['id']}-sym{symmetry}", "board": board, "point": point,
                   "side": case.get("side", 1), "options": course_options({"center_first": False}),
                   "expected_foul": case["foul"], "expected_result": case.get("result")}


def random_cases(count, seed):
    rng = random.Random(seed)
    for index in range(count):
        point = (rng.randrange(15), rng.randrange(15)) if index % 3 == 0 else (7, 7)
        board = [[0] * 15 for _ in range(15)]
        for row in range(15):
            for col in range(15):
                # Mix line-heavy local positions and scattered full-board states.
                near = abs(row - point[0]) <= 5 and abs(col - point[1]) <= 5
                if near or index % 3 == 0:
                    board[row][col] = rng.choices((0, 1, 2), weights=(5, 4, 1))[0]
        board[point[0]][point[1]] = 0
        yield {"id": f"random-{seed}-{index}", "board": board, "point": point,
               "side": 2 if index % 7 == 0 else 1, "options": course_options()}


def line_cases():
    # Exhaust all 3^8 assignments in a nine-point horizontal line with an
    # empty center, plus a crossing black three to expose false-three counts.
    for index, cells in enumerate(itertools.product(range(3), repeat=8)):
        board = [[0] * 15 for _ in range(15)]
        for col, cell in zip((3, 4, 5, 6, 8, 9, 10, 11), cells):
            board[7][col] = cell
        board[6][7] = board[8][7] = 1
        yield {"id": f"line-{index}", "board": board, "point": (7, 7), "side": 1, "options": course_options()}


def expected(case):
    before = CourseReferee(case["board"])
    point, side, config = tuple(case["point"]), case["side"], case["options"]
    playable, legal = before.playable(point, side, config), before.legal(point, side, config)
    board = [row[:] for row in case["board"]]
    if board[point[0]][point[1]]:
        raise ValueError("query point is occupied")
    board[point[0]][point[1]] = side
    after = CourseReferee(board)
    result, _ = after.after(point, side)
    value = {"playable": int(playable), "legal": int(legal), "foul": after.foul(point), "result": result,
             "winning": int(legal and result == ("black_win" if side == 1 else "white_win"))}
    if "expected_foul" in case and value["foul"] != case["expected_foul"]:
        raise ValueError(f"Python oracle fails known fixture {case['id']}: {value}")
    if case.get("expected_result") and value["result"] != case["expected_result"]:
        raise ValueError(f"Python oracle fails known result {case['id']}: {value}")
    return value


def compare(probe, cases, check_filters=False):
    lines, expected_values = [], []
    started = time.perf_counter()
    for case in cases:
        config = case["options"]
        cells = "".join(".XO"[cell] for row in case["board"] for cell in row)
        row, col = case["point"]
        opening = ("any", "upper", "lower").index(config["white_opening"])
        lines.append(f"{case['side']} {int(config['center_first'])} {opening} {row} {col} {cells}")
        expected_values.append(expected(case))
    oracle_seconds = time.perf_counter() - started
    result = subprocess.run([str(probe)], input="\n".join(lines) + "\n", text=True,
                            capture_output=True, timeout=60)
    if result.returncode:
        raise ValueError(f"C rules probe failed ({result.returncode}): {result.stderr}")
    actual = [json.loads(line) for line in result.stdout.splitlines()]
    if len(actual) != len(cases):
        raise ValueError("C probe response count mismatch")
    failures, filters_checked = [], 0
    for case, want, got in zip(cases, expected_values, actual):
        candidate = got.pop("candidate")
        if want != got:
            failures.append({"case": case, "python": want, "c": got})
        if check_filters and want["legal"] and not candidate:
            before = CourseReferee(case["board"])
            if not before.winning_points(case["side"], case["options"]):
                filters_checked += 1
                board = [row[:] for row in case["board"]]
                row, col = case["point"]
                board[row][col] = case["side"]
                if CourseReferee(board).winning_points(case["side"], case["options"]):
                    failures.append({"case": case, "error": "candidate filter dropped a forcing move"})
    return {"queries": len(cases), "passed": len(cases) - len(failures), "failures": failures,
            "filters_checked": filters_checked, "oracle_seconds": round(oracle_seconds, 3), "foul_counts": dict(Counter(v["foul"] for v in expected_values))}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--probe", type=Path, required=True)
    parser.add_argument("--fixtures", type=Path, default=ROOT / "tests/positions/course_rules.json")
    parser.add_argument("--random", type=int, default=300)
    parser.add_argument("--seed", type=int, default=20261109)
    parser.add_argument("--exhaustive-lines", action="store_true")
    parser.add_argument("--check-filters", action="store_true")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    if args.random < 0:
        parser.error("random count must be nonnegative")
    cases = list(fixture_cases(args.fixtures)) + list(random_cases(args.random, args.seed))
    if args.exhaustive_lines:
        cases += list(line_cases())
    report = compare(args.probe.resolve(), cases, args.check_filters)
    report.update(seed=args.seed, random=args.random, exhaustive_lines=args.exhaustive_lines,
                  probe_sha256=hashlib.sha256(args.probe.read_bytes()).hexdigest(),
                  oracle_sha256=hashlib.sha256((ROOT / "tools/course_referee.py").read_bytes()).hexdigest())
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({**report, "failures": report["failures"][:3]}, indent=2))
    return 0 if not report["failures"] else 1


if __name__ == "__main__":
    sys.exit(main())
