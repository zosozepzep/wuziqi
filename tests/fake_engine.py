"""Fault-injection fixture for arena process management."""
import argparse
import sys
import time
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from game_record import Position

parser = argparse.ArgumentParser()
parser.add_argument("--fault", default="none")
parser.add_argument("--size", type=int, default=5)
parser.add_argument("--rules", default="freestyle")
parser.add_argument("--center-first", type=int, default=1)
parser.add_argument("--white-opening", default="any")
args, _ = parser.parse_known_args()
rule_name = "course2025" if args.rules == "renju" else args.rules
position = Position(args.size, rule_name, {"center_first": bool(args.center_first), "white_opening": args.white_opening} if rule_name == "course2025" else None)
for line in sys.stdin:
    fields = line.split()
    if not fields:
        continue
    if fields == ["quit"]:
        print("BYE", flush=True)
        break
    if fields == ["info"]:
        print("ERROR unknown_command", flush=True)
    elif fields[0] == "play":
        side = position.side_name
        row, col = int(fields[1]) - 1, int(fields[2]) - 1
        position.play(row, col)
        print(f"OK {side} {row + 1} {col + 1} {position.result}", flush=True)
    elif fields == ["genmove"]:
        if args.fault == "timeout":
            time.sleep(10)
        if args.fault == "crash":
            sys.exit(7)
        if args.fault == "oversize":
            print("x" * 10000, flush=True)
            continue
        if args.fault == "illegal":
            print(f"MOVE {position.side_name} 0 0 ongoing", flush=True)
            continue
        if args.fault == "false_no_move":
            print("ERROR no_legal_move", flush=True)
            continue
        if args.fault == "stderr":
            print("diagnostic" * 20000, file=sys.stderr, flush=True)
        side = position.side_name
        if args.fault == "foul":
            row, col = 7, 7
        else:
            row, col = next((r,c) for r in range(position.size) for c in range(position.size) if position.is_legal(r, c))
        position.play(row, col)
        print(f"MOVE {side} {row + 1} {col + 1} {position.result}", flush=True)
