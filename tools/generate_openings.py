"""Generate deterministic, symmetry-deduplicated paired-match openings."""
import argparse
import hashlib
import json
import random
from pathlib import Path
from game_record import Position, normalize_options


def family(moves, size):
    variants = []
    for symmetry in range(8):
        stones = []
        for index, (row, col) in enumerate(moves):
            if symmetry >= 4:
                col = size - 1 - col
            for _ in range(symmetry % 4):
                row, col = col, size - 1 - row
            stones.append((index % 2 + 1, row, col))
        variants.append(tuple(sorted(stones)))
    return hashlib.sha256(repr(min(variants)).encode()).hexdigest()[:20]


def generate(count, seed, size=15, rules="freestyle", exclude=(), rules_options=None):
    rng, openings, seen = random.Random(seed), [], set(exclude)
    for attempt in range(count * 1000):
        position = Position(size, rules, rules_options)
        center = size // 2
        position.play(center, center)
        length = rng.choice((4, 6, 8))
        while len(position.moves) < length and position.result == "ongoing":
            row, col = rng.randrange(max(0, center - 3), min(size, center + 4)), rng.randrange(max(0, center - 3), min(size, center + 4))
            if position.is_legal(row, col):
                position.play(row, col)
        identifier = family(position.moves, size)
        if position.result != "ongoing" or identifier in seen:
            continue
        seen.add(identifier)
        openings.append({"id": f"seed{seed}-{len(openings):03d}", "family": identifier, "moves": position.moves})
        if len(openings) == count:
            return openings
    raise ValueError("could not generate enough distinct openings")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--count", type=int, default=100)
    parser.add_argument("--seed", type=int, required=True)
    parser.add_argument("--exclude", type=Path, action="append", default=[])
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--split", choices=("development", "heldout"), default="heldout")
    parser.add_argument("--rules", choices=("freestyle", "exact-five", "course2025"), default="freestyle")
    parser.add_argument("--white-opening", choices=("any", "upper", "lower"), default="any")
    parser.add_argument("--center-first", type=int, choices=(0, 1), default=1)
    args = parser.parse_args()
    if args.count <= 0:
        parser.error("count must be positive")
    if args.rules != "course2025" and (args.white_opening != "any" or args.center_first != 1):
        parser.error("opening options require course2025")
    options = normalize_options(args.rules, {"center_first": bool(args.center_first), "white_opening": args.white_opening} if args.rules == "course2025" else None)
    excluded = []
    for path in args.exclude:
        data = json.loads(path.read_text(encoding="utf-8"))
        if data["size"] != 15 or data["rules"] != args.rules or normalize_options(args.rules, data.get("rules_options")) != options:
            parser.error("exclusion set must use matching rules and opening options")
        excluded += [family(o["moves"], 15) for o in data["openings"]]
    data = {"schema_version": 1, "size": 15, "rules": args.rules, "split": args.split,
            "seed": args.seed, "openings": generate(args.count, args.seed, rules=args.rules, exclude=excluded, rules_options=options)}
    if args.rules == "course2025":
        data.update(rules_version=1, rules_options=options)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("x", encoding="utf-8") as stream:
        json.dump(data, stream, indent=2)
        stream.write("\n")
    print(f"Saved {len(data['openings'])} openings to {args.output}")


if __name__ == "__main__":
    main()
