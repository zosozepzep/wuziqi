"""Generate openings that a strong engine judges balanced.

Random openings under the course rules mostly favour black, often decisively,
so colour-split results on them say little about how well a program plays
white. Here every random candidate is searched by Rapfi for a fixed number of
nodes and kept only when its evaluation, seen from black, lies within a
window. The output has the same format as generate_openings.py.
"""
import argparse
import json
import os
import random
import re
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from game_record import Position, normalize_options
from generate_openings import family

OPTIONS = {"center_first": True, "white_opening": "any"}


def black_score(text, stones):
    """Engine evaluation text (for the side to move) as a number for black; None for a forced result."""
    if "M" in text:
        return None
    return int(text) if stones % 2 == 0 else -int(text)


def candidates(seed, exclude):
    """Endless stream of distinct random openings: the centre plus 2..5 legal stones within 3 of it."""
    rng, seen = random.Random(seed), set(exclude)
    while True:
        position = Position(15, "course2025", OPTIONS)
        position.play(7, 7)
        length = rng.choice((3, 4, 5, 6))
        while len(position.moves) < length and position.result == "ongoing":
            row, col = rng.randrange(4, 11), rng.randrange(4, 11)
            if position.is_legal(row, col):
                position.play(row, col)
        identifier = family(position.moves, 15)
        if position.result == "ongoing" and identifier not in seen:
            seen.add(identifier)
            yield identifier, position.moves


def evaluate(engine, moves, nodes):
    lines = ["START 15", "INFO rule 4", "INFO thread_num 1", f"INFO max_node {nodes}", "INFO timeout_turn 60000",
             "INFO timeout_match 100000000", "INFO time_left 100000000", "BOARD"]
    for index, (row, col) in enumerate(moves):
        lines.append(f"{col},{row},{1 if index % 2 == len(moves) % 2 else 2}")
    # The engine occasionally hangs or exits without an answer; such a candidate is skipped.
    try:
        done = subprocess.run([engine], input="\n".join(lines + ["DONE", "END"]) + "\n", capture_output=True,
                              text=True, cwd=os.path.dirname(engine), timeout=30)
    except subprocess.TimeoutExpired:
        return "failed"
    found = re.findall(r"Speed \S+ \| Depth \S+ \| Eval (\S+) \|", done.stdout)
    return black_score(found[-1], len(moves)) if found else "failed"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--count", type=int, required=True)
    parser.add_argument("--seed", type=int, required=True)
    parser.add_argument("--window", type=int, default=60, help="keep openings with |evaluation for black| <= window")
    parser.add_argument("--nodes", type=int, default=300000)
    parser.add_argument("--exclude", type=Path, action="append", default=[])
    parser.add_argument("--engine", default="enemy/rapfi/pbrain-rapfi-windows-avx2.exe")
    parser.add_argument("--split", choices=("development", "heldout"), default="heldout")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    engine = os.path.abspath(args.engine)
    excluded = [family(o["moves"], 15) for path in args.exclude
                for o in json.loads(path.read_text(encoding="utf-8"))["openings"]]
    stream, openings, tried, failed = candidates(args.seed, excluded), [], 0, 0
    with ThreadPoolExecutor(max_workers=8) as pool:
        while len(openings) < args.count:
            batch = [next(stream) for _ in range(64)]
            scores = pool.map(lambda item: evaluate(engine, item[1], args.nodes), batch)
            for (identifier, moves), score in zip(batch, scores):
                tried += 1
                if score == "failed":
                    failed += 1
                elif score is not None and abs(score) <= args.window and len(openings) < args.count:
                    openings.append({"id": f"balanced{args.seed}-{len(openings):03d}", "family": identifier,
                                     "moves": moves, "black_evaluation": score})
    data = {"schema_version": 1, "size": 15, "rules": "course2025", "split": args.split, "seed": args.seed,
            "openings": openings, "rules_version": 1, "rules_options": normalize_options("course2025", OPTIONS),
            "selection": {"engine": os.path.basename(engine), "nodes": args.nodes, "window": args.window,
                          "candidates_tried": tried, "engine_failures": failed}}
    with args.output.open("x", encoding="utf-8") as out:
        json.dump(data, out, indent=2)
        out.write("\n")
    print(f"Saved {len(openings)} openings to {args.output} ({tried} candidates tried)")


if __name__ == "__main__":
    main()
