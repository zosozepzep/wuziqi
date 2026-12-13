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

Sample = namedtuple("Sample", "moves result move eval top_moves top_evals", defaults=((), ()))
MAX_TOPK = 5
LINE = re.compile(r"15,Renju,([A-O0-9]*),([012]),([A-O]\d{1,2}\(-?\d+\)(?:\|[A-O]\d{1,2}\(-?\d+\))*)")
ITEM = re.compile(r"([A-O]\d{1,2})\((-?\d+)\)")
EVAL_LIMIT = 30000


def parse_line(line):
    """Sample, or None for a malformed line (for example one cut off by a killed process).
    Supports both single-PV 'H9(-221)' and Multi-PV 'H9(-187)|I10(-248)|...' formats."""
    match = LINE.fullmatch(line.strip())
    if not match:
        return None
    try:
        moves = from_rapfi(match[1])
    except ValueError:
        return None
    occupied = set(moves)
    if len(occupied) != len(moves):
        return None
    top_moves, top_evals = [], []
    seen_cand = set()
    for part in match[3].split("|"):
        im = ITEM.fullmatch(part)
        if not im:
            return None
        try:
            (mv,) = from_rapfi(im[1])
        except ValueError:
            return None
        ev = max(-EVAL_LIMIT, min(EVAL_LIMIT, int(im[2])))
        if not top_moves:
            if mv in occupied:
                return None
            top_moves.append(mv)
            top_evals.append(ev)
            seen_cand.add(mv)
        elif mv not in occupied and mv not in seen_cand and len(top_moves) < MAX_TOPK:
            top_moves.append(mv)
            top_evals.append(ev)
            seen_cand.add(mv)
    if not top_moves:
        return None
    return Sample(moves, int(match[2]), top_moves[0], top_evals[0], tuple(top_moves), tuple(top_evals))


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
                position = Position(15, "course2025", COURSE)
                board = np.zeros((15, 15), dtype=np.uint8)
                for index, (row, col) in enumerate(game[0].moves):
                    position.play(row, col)
                    board[row, col] = 1 + index % 2
                for sample in game:
                    side = side_to_move(sample)
                    key = (board.tobytes(), side)
                    if key in seen:
                        stats["duplicates"] += 1
                    else:
                        seen.add(key)
                        tm = [-1] * MAX_TOPK
                        te = [-32000] * MAX_TOPK
                        cands_m = sample.top_moves if sample.top_moves else (sample.move,)
                        cands_e = sample.top_evals if sample.top_evals else (sample.eval,)
                        k_out = 0
                        for cm, ce in zip(cands_m, cands_e):
                            if k_out == 0 or position.is_legal(cm[0], cm[1]):
                                tm[k_out] = cm[0] * 15 + cm[1]
                                te[k_out] = ce
                                k_out += 1
                                if k_out >= MAX_TOPK:
                                    break
                        rows.append((board.copy(), side, sample.move[0] * 15 + sample.move[1],
                                     to_move_wins(sample), sample.eval, game_id, tm, te, k_out))
                    position.play(*sample.move)
                    board[sample.move] = side
                game_id += 1
    stats["samples"] = len(rows)
    if not rows:
        raise ValueError("no usable samples")
    validation = np.random.default_rng(seed).random(game_id) < val_fraction
    game = np.array([row[5] for row in rows], dtype=np.int32)
    top_count = np.array([row[8] for row in rows], dtype=np.uint8)
    stats["multipv_samples"] = int((top_count > 1).sum())
    np.savez_compressed(
        out_npz, board=np.stack([row[0] for row in rows]),
        side=np.array([row[1] for row in rows], dtype=np.uint8),
        move=np.array([row[2] for row in rows], dtype=np.int16),
        result=np.array([row[3] for row in rows], dtype=np.uint8),
        eval=np.array([row[4] for row in rows], dtype=np.int16),
        top_moves=np.array([row[6] for row in rows], dtype=np.int16),
        top_evals=np.array([row[7] for row in rows], dtype=np.int16),
        top_count=top_count,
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
