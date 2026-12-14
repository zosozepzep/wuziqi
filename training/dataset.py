"""Turn Rapfi self-play text output into a training set.

Input line: 15,Renju,<moves>,<result>,<best move>(<eval>)
  result: 2 = the side to move went on to win, 0 = lost, 1 = draw.
Every game is replayed with the course referee, so a position on which Rapfi
and the course rules disagree never reaches training. A draw counts as a
white win, as in the 2026 match rules.
"""
import argparse
import hashlib
import json
import re
import sys
from collections import namedtuple
from pathlib import Path

import numpy as np

from .openings import COURSE, Position, from_rapfi

ROOT = Path(__file__).resolve().parent.parent
if str(ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(ROOT / "tools"))
from generate_openings import family as opening_family  # noqa: E402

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


def _board_digest(board_bytes, side):
    return hashlib.blake2b(board_bytes + bytes((int(side),)), digest_size=12).digest()


def _load_excluded_board_digests(npz_paths):
    excluded = set()
    for path in npz_paths:
        p = Path(path)
        if not p.exists():
            continue
        with np.load(p) as archive:
            boards = archive["board"]
            sides = archive["side"]
            for b, s in zip(boards, sides):
                excluded.add(_board_digest(b.tobytes(), int(s)))
    return excluded


def _load_eval_families(json_paths):
    fams = set()
    max_len = 0
    for path in json_paths:
        p = Path(path)
        if not p.exists():
            continue
        obj = json.loads(p.read_text(encoding="utf-8"))
        for o in obj.get("openings", []):
            moves = o["moves"]
            # 1-stone center opening (H8) is shared by all centre-first games; guard len >= 2.
            if len(moves) >= 2:
                fams.add(opening_family(moves, 15))
                if len(moves) > max_len:
                    max_len = len(moves)
    return fams, max_len


def build(shard_paths, out_npz, val_fraction=0.05, seed=1,
          max_mate_tail=-1, exclude_npzs=(), exclude_eval_jsons=()):
    stats = {"bad_lines": 0, "games": 0, "rejected_games": {}, "duplicates": 0,
             "excluded_duplicates": 0, "mate_tail_skipped": 0, "samples": 0,
             "black_wins": 0, "plies": 0}
    excluded_seen = _load_excluded_board_digests(exclude_npzs) if exclude_npzs else set()
    seen = set()
    eval_fams, eval_max_len = _load_eval_families(exclude_eval_jsons) if exclude_eval_jsons else (set(), 0)
    rows, game_id = [], 0
    for path in sorted(map(str, shard_paths)):
        with open(path, encoding="ascii", errors="replace") as stream:
            for game in games(stream, stats):
                reason = check_game(game)
                if reason:
                    stats["rejected_games"][reason] = stats["rejected_games"].get(reason, 0) + 1
                    continue
                if eval_fams:
                    leaked = False
                    if len(game[0].moves) <= eval_max_len and len(game[0].moves) >= 2:
                        if opening_family(game[0].moves, 15) in eval_fams:
                            leaked = True
                    if not leaked:
                        for sample in game:
                            n_stones = len(sample.moves)
                            if n_stones > eval_max_len:
                                break
                            if n_stones >= 2 and opening_family(sample.moves, 15) in eval_fams:
                                leaked = True
                                break
                    if leaked:
                        stats["rejected_games"]["eval_d4_leak"] = stats["rejected_games"].get("eval_d4_leak", 0) + 1
                        continue
                stats["games"] += 1
                stats["plies"] += len(game[-1].moves) + 1
                stats["black_wins"] += not white_wins(game[0])
                position = Position(15, "course2025", COURSE)
                board = np.zeros((15, 15), dtype=np.uint8)
                for index, (row, col) in enumerate(game[0].moves):
                    position.play(row, col)
                    board[row, col] = 1 + index % 2
                mate_tail = 0
                game_added = 0
                for sample in game:
                    side = side_to_move(sample)
                    is_mate_tail = (abs(sample.eval) >= 20000 and len(sample.top_moves) <= 1)
                    skip_tail = False
                    if max_mate_tail >= 0:
                        if is_mate_tail:
                            if mate_tail >= max_mate_tail:
                                skip_tail = True
                            else:
                                mate_tail += 1
                        else:
                            mate_tail = 0
                    if skip_tail:
                        stats["mate_tail_skipped"] += 1
                    else:
                        key = _board_digest(board.tobytes(), side) if excluded_seen else (board.tobytes(), side)
                        if excluded_seen and key in excluded_seen:
                            stats["excluded_duplicates"] += 1
                        elif key in seen:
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
                            game_added += 1
                    position.play(*sample.move)
                    board[sample.move] = side
                if game_added > 0:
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
    parser.add_argument("--max-mate-tail", type=int, default=-1,
                        help="cap consecutive post-mate single-PV tail plies per game (-1 disables)")
    parser.add_argument("--exclude-npz", action="append", default=[],
                        help="existing .npz datasets whose (board, side) positions are excluded")
    parser.add_argument("--exclude-eval-json", action="append", default=[],
                        help="evaluation opening JSONs whose D4 families block matching games")
    args = parser.parse_args()
    stats = build(
        args.shards, args.out,
        max_mate_tail=args.max_mate_tail,
        exclude_npzs=args.exclude_npz,
        exclude_eval_jsons=args.exclude_eval_json,
    )
    text = json.dumps(stats, indent=2)
    print(text)
    if args.stats:
        Path(args.stats).write_text(text + "\n", encoding="utf-8")


if __name__ == "__main__":
    sys.exit(main())
