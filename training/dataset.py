"""Turn Rapfi self-play text output into a training set.

Input line: 15,Renju,<moves>,<result>,<best move>(<eval>)
  result: 2 = the side to move went on to win, 0 = lost, 1 = draw.
Every game is replayed with the course referee, so a position on which Rapfi
and the course rules disagree never reaches training. A draw counts as a
white win, as in the 2026 match rules.
"""
import argparse
import json
import re
import sys
from collections import namedtuple
from pathlib import Path

import numpy as np

from .openings import COURSE, Position, from_rapfi

Sample = namedtuple("Sample", "moves result move eval")
LINE = re.compile(r"15,Renju,([A-O0-9]*),([012]),([A-O]\d{1,2})\((-?\d+)\)")
EVAL_LIMIT = 30000


def parse_line(line):
    """Sample, or None for a malformed line (for example one cut off by a killed process)."""
    match = LINE.fullmatch(line.strip())
    if not match:
        return None
    try:
        moves, (move,) = from_rapfi(match[1]), from_rapfi(match[3])
    except ValueError:
        return None
    if len(set(moves)) != len(moves) or move in moves:
        return None
    return Sample(moves, int(match[2]), move, max(-EVAL_LIMIT, min(EVAL_LIMIT, int(match[4]))))


def games(lines, stats):
    """Group consecutive samples into games: each line extends the previous one by its best move."""
    game = []
    for line in lines:
        if not line.strip():
            continue
        sample = parse_line(line)
        if sample is None:
            stats["bad_lines"] += 1
            continue
        if game and sample.moves != game[-1].moves + [game[-1].move]:
            yield game
            game = []
        game.append(sample)
    if game:
        yield game


def side_to_move(sample):
    return 1 + len(sample.moves) % 2


def to_move_wins(sample):
    if sample.result == 1:
        return int(side_to_move(sample) == 2)
    return int(sample.result == 2)


def white_wins(sample):
    return to_move_wins(sample) == (side_to_move(sample) == 2)


def check_game(game):
    """Replay under course rules. None when legal and consistent, else the reason."""
    position = Position(15, "course2025", COURSE)
    try:
        for row, col in game[0].moves:
            position.play(row, col)
        for sample in game:
            if position.result != "ongoing":
                return "continues_after_end"
            if not position.is_legal(*sample.move):
                return "illegal_move"
            position.play(*sample.move)
    except ValueError:
        return "illegal_opening"
    outcomes = {white_wins(sample) for sample in game}
    if len(outcomes) != 1:
        return "inconsistent_result"
    if position.result not in ("ongoing", "white_win" if outcomes.pop() else "black_win"):
        return "wrong_winner"
    return None


def build(shard_paths, out_npz, val_fraction=0.05, seed=1):
    stats = {"bad_lines": 0, "games": 0, "rejected_games": {}, "duplicates": 0, "samples": 0,
             "black_wins": 0, "plies": 0}
    rows, seen, game_id = [], set(), 0
    for path in sorted(map(str, shard_paths)):
        with open(path, encoding="ascii", errors="replace") as stream:
            for game in games(stream, stats):
                reason = check_game(game)
                if reason:
                    stats["rejected_games"][reason] = stats["rejected_games"].get(reason, 0) + 1
                    continue
                stats["games"] += 1
                stats["plies"] += len(game[-1].moves) + 1
                stats["black_wins"] += not white_wins(game[0])
                board = np.zeros((15, 15), dtype=np.uint8)
                for index, (row, col) in enumerate(game[0].moves):
                    board[row, col] = 1 + index % 2
                for sample in game:
                    side = side_to_move(sample)
                    key = (board.tobytes(), side)
                    if key in seen:
                        stats["duplicates"] += 1
                    else:
                        seen.add(key)
                        rows.append((board.copy(), side, sample.move[0] * 15 + sample.move[1],
                                     to_move_wins(sample), sample.eval, game_id))
                    board[sample.move] = side
                game_id += 1
    stats["samples"] = len(rows)
    if not rows:
        raise ValueError("no usable samples")
    validation = np.random.default_rng(seed).random(game_id) < val_fraction
    game = np.array([row[5] for row in rows], dtype=np.int32)
    np.savez_compressed(
        out_npz, board=np.stack([row[0] for row in rows]),
        side=np.array([row[1] for row in rows], dtype=np.uint8),
        move=np.array([row[2] for row in rows], dtype=np.int16),
        result=np.array([row[3] for row in rows], dtype=np.uint8),
        eval=np.array([row[4] for row in rows], dtype=np.int16),
        game=game, split=validation[game].astype(np.uint8))
    stats["validation_samples"] = int(validation[game].sum())
    return stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("shards", nargs="+")
    parser.add_argument("--out", required=True)
    parser.add_argument("--stats")
    args = parser.parse_args()
    stats = build(args.shards, args.out)
    text = json.dumps(stats, indent=2)
    print(text)
    if args.stats:
        Path(args.stats).write_text(text + "\n", encoding="utf-8")


if __name__ == "__main__":
    sys.exit(main())
