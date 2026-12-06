"""Spot-check an engine's black forbidden points against the course referee.

Works for Yixin and, with --protocol rapfi, for Rapfi (same YX commands).

Uses the engine's public YXBOARD/YXSHOWFORBID commands. Fixture positions are
balanced with distant stones because Yixin infers the mover's color by counts.
This is a compatibility check, not a proof of identical rule implementations.
"""
import argparse
import hashlib
import json
from pathlib import Path

from check_course_rules import fixture_cases
from course_referee import CourseReferee
from generate_openings import generate
from yixin_engine import YixinEngine
from rapfi_engine import RapfiEngine


def forbidden(engine, board):
    engine._exchange("START 15", lambda s: s == "OK")
    lines = ["YXBOARD"]
    stones = [[(r,c) for r in range(15) for c in range(15) if board[r][c]==side] for side in (1,2)]
    if len(stones[0]) != len(stones[1]):
        raise ValueError("compatibility probes require equal black/white counts")
    # Yixin's import uses chronological order, including the black first stone.
    for black,white in zip(*stones):
        for (row,col),side in ((black,1),(white,2)):
            lines.append(f"{col},{row},{side}")
    line, _ = engine._exchange("\n".join(lines+["DONE", "YXSHOWFORBID"]), lambda s: s.startswith("FORBID "))
    engine._exchange("ABOUT", lambda s: s.startswith('name="'))
    text = line.removeprefix("FORBID ").removesuffix(".")
    if len(text) % 4 or (text and not text.isdigit()):
        raise ValueError("invalid forbidden-point response")
    return {(int(text[i+2:i+4]), int(text[i:i+2])) for i in range(0, len(text), 4)}


def cases():
    root = Path(__file__).resolve().parents[1]
    for case in fixture_cases(root/"tests/positions/course_rules.json"):
        if case["side"] != 1:
            continue
        board = [row[:] for row in case["board"]]
        counts = [sum(row.count(side) for row in board) for side in (1,2)]
        row, col = case["point"]
        fillers = sorted(((r,c) for r in range(15) for c in range(15)
                          if board[r][c]==0 and (r,c)!=(row,col)),
                         key=lambda p:(-max(abs(p[0]-row),abs(p[1]-col)),p))
        for r,c in fillers:
            if counts[0] == counts[1]: break
            side = 1 if counts[0] < counts[1] else 2
            board[r][c] = side
            counts[side-1] += 1
        yield case["id"]+"-balanced",board,[tuple(case["point"])]
    for opening in generate(32,860912,rules="course2025"):
        board = [[0]*15 for _ in range(15)]
        for i,(r,c) in enumerate(opening["moves"]): board[r][c] = i%2+1
        yield opening["id"],board,[(r,c) for r in range(15) for c in range(15) if not board[r][c]]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine",type=Path,required=True)
    parser.add_argument("--output",type=Path,required=True)
    parser.add_argument("--protocol",choices=("yixin","rapfi"),default="yixin")
    args = parser.parse_args()
    binary = args.engine.resolve()
    engine = {"yixin":YixinEngine,"rapfi":RapfiEngine}[args.protocol]([str(binary)],binary.parent,
                        {"size":15,"rules":"course2025","time_ms":100,"hard_timeout_ms":2000})
    report = {"engine_sha256":hashlib.sha256(binary.read_bytes()).hexdigest(),
              "queries":0,"positions":0,"failures":[]}
    try:
        report["identity"] = engine.detect()
        for name,board,points in cases():
            actual = forbidden(engine,board)
            referee = CourseReferee(board)
            report["positions"] += 1
            for point in points:
                expected = not referee.legal(point,1,{"center_first":False,"white_opening":"any"})
                report["queries"] += 1
                if (point in actual) != expected:
                    report["failures"].append({"id":name,"point":point,"expected_forbidden":expected,"board":board})
    finally:
        engine.close()
    report["passed"] = report["queries"] - len(report["failures"])
    args.output.parent.mkdir(parents=True,exist_ok=True)
    args.output.write_text(json.dumps(report,indent=2)+"\n",encoding="utf-8")
    print(json.dumps({k:v for k,v in report.items() if k!='failures'},indent=2))
    print('mismatches:',len(report['failures']))


if __name__ == "__main__":
    main()
