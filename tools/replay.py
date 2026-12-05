"""Validate complete JSONL records; optionally print a final position."""
import argparse
import json
import sys
from pathlib import Path
from game_record import validate_record


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("records", type=Path)
    parser.add_argument("--show", help="game id to display")
    args = parser.parse_args()
    count = 0
    try:
        with args.records.open(encoding="utf-8") as stream:
            for number, line in enumerate(stream, 1):
                if not line.strip():
                    continue
                record = json.loads(line)
                position = validate_record(record)
                count += 1
                if args.show == record["game_id"]:
                    print(f"{record['game_id']} {record['result']} {record['termination']}")
                    for row in position.board:
                        print(" ".join(".XO"[cell] for cell in row))
        print(f"Validated {count} game records")
        return 0
    except (ValueError, KeyError, TypeError, OSError) as exc:
        print(f"replay: invalid record/file: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
