"""Starting positions for Rapfi self-play, as Rapfi position strings.

A position string is a run of moves such as H8G9H10: column letter (A = column
0), then the 1-based row. Black moves first.
"""
import json
import random
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
from game_record import Position  # noqa: E402

COURSE = {"center_first": True, "white_opening": "any"}


def to_rapfi(moves):
    return "".join(f"{chr(ord('A') + col)}{row + 1}" for row, col in moves)


def from_rapfi(text):
    if not re.fullmatch(r"(?:[A-O](?:1[0-5]|[1-9]))*", text):
        raise ValueError(f"invalid position string: {text[:40]!r}")
    return [(int(number) - 1, ord(letter) - ord("A")) for letter, number in re.findall(r"([A-O])(\d+)", text)]


def random_openings(count, seed):
    """Centre stone plus 2..7 random legal moves within distance 4 of the centre."""
    rng = random.Random(seed)
    seen, result = set(), []
    while len(result) < count:
        position = Position(15, "course2025", COURSE)
        position.play(7, 7)
        for _ in range(rng.randint(2, 7)):
            choices = [(r, c) for r in range(3, 12) for c in range(3, 12) if position.is_legal(r, c)]
            position.play(*rng.choice(choices))
            if position.result != "ongoing":
                break
        text = to_rapfi(position.moves)
        if position.result == "ongoing" and text not in seen:
            seen.add(text)
            result.append(text)
    return result


def from_records(paths, per_game, seed, white=None, white_per_game=None):
    """Mid-game positions of normally finished course games (move 6 up to 4 before the end).

    Games in which the engine with key `white` played white give white_per_game
    positions instead of per_game."""
    rng = random.Random(seed)
    seen, result = set(), []
    for path in sorted(map(str, paths)):
        with open(path, encoding="utf-8") as stream:
            for line in stream:
                game = json.loads(line)
                if game.get("rules") != "course2025" or game.get("termination") != "normal":
                    continue
                moves = [(move["row"], move["col"]) for move in game["moves"]]
                if not moves or moves[0] != (7, 7) or len(moves) - 4 < 6:
                    continue
                lengths = range(6, len(moves) - 3)
                wanted = white_per_game if white is not None and game.get("white") == white else per_game
                for length in rng.sample(lengths, min(wanted, len(lengths))):
                    text = to_rapfi(moves[:length])
                    if text not in seen:
                        seen.add(text)
                        result.append(text)
    return result


def main():
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--random", type=int, default=0)
    parser.add_argument("--seed", type=int, required=True)
    parser.add_argument("--records", nargs="*", default=[])
    parser.add_argument("--per-game", type=int, default=3)
    parser.add_argument("--white", help="engine key whose games as white give --white-per-game positions")
    parser.add_argument("--white-per-game", type=int)
    parser.add_argument("--out", required=True)
    args = parser.parse_args()
    openings = random_openings(args.random, args.seed) + from_records(
        args.records, args.per_game, args.seed, args.white, args.white_per_game)
    openings = list(dict.fromkeys(openings))
    random.Random(args.seed).shuffle(openings)
    Path(args.out).write_text("\n".join(openings) + "\n", encoding="ascii")
    print(len(openings), "openings")


if __name__ == "__main__":
    main()
