"""Run independent position fixtures through the C analysis executable."""
import argparse
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path
from game_record import normalize_options
from course_referee import CourseReferee
from course_proof import verify as verify_course_proof


def probe_position(probe, case, options):
    size = case["size"]
    cells = [["."] * size for _ in range(size)]
    for color, symbol in (("black", "X"), ("white", "O")):
        for row, col in case[color]:
            if not 0 <= row < size or not 0 <= col < size or cells[row][col] != ".":
                raise ValueError("invalid fixture stone")
            cells[row][col] = symbol
    text = f"{size} {case['side']} {case['rules']}\n" + "\n".join("".join(row) for row in cells) + "\n"
    options = list(options)
    config = normalize_options(case["rules"], case.get("rules_options"))
    defaults = [6, 4, 1, 1, 8, 1000, 0, 0]
    options += defaults[len(options):]
    options += [int(config.get("center_first", True)), ("any", "upper", "lower").index(config.get("white_opening", "any")), case.get("fast_threats", 1)]
    options += [case.get("window_ordering", 1), case.get("keep_fours", 1), case.get("verify_wins", 1)]
    options += [case.get("use_nn", int(os.environ.get("GOMOKU_TACTICS_NN", "0")))]
    if case.get("vcf_only"):
        options += ["--vcf-only"]
    with tempfile.NamedTemporaryFile(mode="w", encoding="ascii", suffix=".pos", delete=False) as stream:
        stream.write(text)
        path = Path(stream.name)
    try:
        result = subprocess.run([str(probe), str(path), *map(str, options)], capture_output=True,
                                text=True, timeout=30)
        if result.returncode:
            raise ValueError(f"probe failed ({result.returncode}): {result.stderr}")
        return json.loads(result.stdout)
    finally:
        path.unlink()


def run_suite(probe, suite):
    rows = []
    for case in suite["cases"]:
        if case.get("kind") == "benchmark":
            continue
        result = probe_position(probe, case, [4, 4, 1, 1, 8, 2000, 0, 0])
        move = [result["row"], result["col"]]
        passed = move in case["acceptable"] if "acceptable" in case else True
        if "forbidden" in case:
            passed = passed and move not in case["forbidden"]
        if case["rules"] == "course2025":
            board = [[0] * case["size"] for _ in range(case["size"])]
            for name, side in (("black", 1), ("white", 2)):
                for row, col in case[name]:
                    board[row][col] = side
            passed = passed and CourseReferee(board).legal(move, 1 if case["side"] == "black" else 2,
                normalize_options(case["rules"], case.get("rules_options")))
        if "score_min" in case:
            passed = passed and result["score"] >= case["score_min"]
        if "score_max" in case:
            passed = passed and result["score"] <= case["score_max"]
        if "min_pv" in case:
            passed = passed and result["vcf"] == "win" and len(result["pv"]) >= case["min_pv"]
        if case["rules"] == "course2025" and result["vcf"] == "win":
            try:
                result["verified_defenses"] = verify_course_proof(case, result["pv"])
            except ValueError as exc:
                result["proof_error"] = str(exc)
                passed = False
        rows.append({"id": case["id"], "passed": passed, **result})
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--probe", type=Path, required=True)
    parser.add_argument("--suite", type=Path, default=Path("tests/positions/suite.json"))
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    rows = run_suite(args.probe.resolve(), json.loads(args.suite.read_text(encoding="utf-8")))
    report = {"passed": sum(row["passed"] for row in rows), "total": len(rows), "cases": rows}
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report, indent=2))
    return 0 if report["passed"] == report["total"] else 1


if __name__ == "__main__":
    sys.exit(main())
