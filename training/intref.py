"""Integer reference inference (numpy only). The C engine must match this
bit for bit; the definition is in the v0.6 plan, section on integer inference."""
import numpy as np

from . import patterns

DIM = 32
KEYS = ("F", "P", "W1", "B1", "W2", "B2", "W3", "B3")
SCORE_LIMIT = 1000000


def load(path):
    with np.load(path) as data:
        weights = {key: data[key] for key in KEYS}
    if weights["F"].shape != (patterns.COUNT, DIM):
        raise ValueError("weights do not match the pattern table")
    return weights


def _layer(weight, bias, x):
    total = bias.astype(np.int64) + weight.astype(np.int64) @ x
    return np.clip(total >> 6, 0, 127)


def evaluate(weights, board, side):
    """(score, out) from the point of view of side (1 black, 2 white) to move."""
    s = side - 1
    ids = patterns.board_ids(board).reshape(-1)
    acc = weights["F"][ids].astype(np.int64).sum(axis=0)
    x = np.clip(acc >> 8, 0, 127)
    x = _layer(weights["W1"][s], weights["B1"][s], x)
    x = _layer(weights["W2"][s], weights["B2"][s], x)
    out = int(weights["B3"][s]) + int(weights["W3"][s].astype(np.int64) @ x)
    score = abs(out) // 8 * (1 if out >= 0 else -1)
    return max(-SCORE_LIMIT, min(SCORE_LIMIT, score)), out


def policy(weights, board, side):
    board = np.asarray(board)
    scores = weights["P"][side - 1][patterns.board_ids(board)].astype(np.int32).sum(axis=2)
    scores[board != 0] = 0
    return scores
