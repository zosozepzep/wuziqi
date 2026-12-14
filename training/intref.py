"""Integer reference inference for the 128-dim 4-phase dual-scale Mix7 NNUE (numpy only).

The C engine (both AVX2 SIMD and scalar C99 fallback) must match bit for bit:
  1. For each cell (r, c), sum 4 directional pattern features F (128-dim) into int16 cell_sum.
  2. Point-wise Clipped-ReLU: h[r, c, k] = clip(cell_sum[r, c, k] >> 3, 0, 127).
  3. Dual-scale 4-phase global value head:
       acc[k]  = sum_{r,c} h[r, c, k]  (128-dim)
       x0      = concat(clip(acc >> 4, 0, 127), clip(acc >> 8, 0, 127))  (256-dim)
       x1      = clip((B1[s, p] + W1[s, p] @ x0) >> 6, 0, 127)           (96-dim)
       x2      = clip((B2[s, p] + W2[s, p] @ x1) >> 6, 0, 127)           (64-dim)
       out     = B3[s, p] + W3[s, p] @ x2
       score   = clamp(trunc(out / 8), -1000000, 1000000)
  4. Spatial-mixing policy head at empty cell (r, c):
       lin    = sum_{d=0..3} P[s][id(r, c, d)]
       nl_ctr = WP[s] @ h[r, c, 0:128]
       nl_sp  = WO[s] @ sum_{orth 4}   h[nb, 0:32]
              + WD[s] @ sum_{diag 4}   h[nb, 0:32]
              + WK[s] @ sum_{knight 8} h[nb, 0:32]
       policy = lin * 4 + trunc((nl_ctr + nl_sp) / 64)
"""
import numpy as np

from . import patterns

DIM = 192
VAL_IN = 384
VAL_H1 = 128
VAL_H2 = 64
VAL_PHASES = 6
POL_PHASES = 4
SPATIAL_DIM = 64
KEYS = ("F", "P", "WP", "WO", "WD", "WK", "W1", "B1", "W2", "B2", "W3", "B3")
SCORE_LIMIT = 1000000


def value_phase(move_count, phases=VAL_PHASES):
    if phases == 6:
        if move_count <= 12:
            return 0
        if move_count <= 22:
            return 1
        if move_count <= 34:
            return 2
        if move_count <= 48:
            return 3
        if move_count <= 68:
            return 4
        return 5
    if move_count <= 16:
        return 0
    if move_count <= 32:
        return 1
    if move_count <= 56:
        return 2
    return 3


def policy_phase(move_count, phases=POL_PHASES):
    if phases <= 1:
        return 0
    if move_count <= 16:
        return 0
    if move_count <= 32:
        return 1
    if move_count <= 56:
        return 2
    return 3

ORTH_OFFSETS = ((-1, 0), (1, 0), (0, -1), (0, 1))
DIAG_OFFSETS = ((-1, -1), (-1, 1), (1, -1), (1, 1))
KNIGHT_OFFSETS = ((-2, -1), (-2, 1), (-1, -2), (-1, 2), (1, -2), (1, 2), (2, -1), (2, 1))


def load(path):
    with np.load(path) as data:
        weights = {key: data[key] for key in KEYS}
    if weights["F"].ndim != 2 or weights["F"].shape[0] != patterns.COUNT:
        raise ValueError("weights do not match the pattern table")
    return weights


def _trunc_div(value, divisor):
    return np.where(value >= 0, value // divisor, -((-value) // divisor))


def _cell_hidden(weights, board):
    ids = patterns.board_ids(board)  # [H, W, 4]
    cell_sum = weights["F"][ids].astype(np.int32).sum(axis=2)
    return np.where(cell_sum <= 0, 0, np.minimum(127, cell_sum >> 3)).astype(np.int32), ids


def _layer(weight, bias, x):
    total = bias.astype(np.int64) + weight.astype(np.int64) @ x
    return np.where(total <= 0, 0, np.minimum(127, total >> 6)).astype(np.int64)


def _sum_offsets(arr, offsets):
    """Sum shifted copies of arr [H, W, C] with zero-padding outside the board."""
    h, w, c = arr.shape
    padded = np.pad(arr, ((2, 2), (2, 2), (0, 0)), mode="constant")
    out = np.zeros((h, w, c), dtype=np.int32)
    for dr, dc in offsets:
        out += padded[2 + dr:2 + dr + h, 2 + dc:2 + dc + w, :]
    return out


def evaluate(weights, board, side):
    """(score, out) from the point of view of side (1 black, 2 white) to move."""
    board = np.asarray(board)
    s = side - 1
    val_phases = int(weights["W1"].shape[1])
    p = value_phase(int((board != 0).sum()), phases=val_phases)
    h, _ = _cell_hidden(weights, board)
    acc = h.astype(np.int64).sum(axis=(0, 1))
    x_lo = np.where(acc <= 0, 0, np.minimum(127, acc >> 4)).astype(np.int64)
    x_hi = np.where(acc <= 0, 0, np.minimum(127, acc >> 8)).astype(np.int64)
    x = np.concatenate((x_lo, x_hi))
    x = _layer(weights["W1"][s, p], weights["B1"][s, p], x)
    x = _layer(weights["W2"][s, p], weights["B2"][s, p], x)
    out = int(weights["B3"][s, p]) + int(weights["W3"][s, p].astype(np.int64) @ x)
    score = abs(out) // 8 * (1 if out >= 0 else -1)
    return max(-SCORE_LIMIT, min(SCORE_LIMIT, score)), out


def policy(weights, board, side):
    board = np.asarray(board)
    s = side - 1
    h, ids = _cell_hidden(weights, board)
    lin = weights["P"][s][ids].astype(np.int32).sum(axis=2)
    if weights["WP"].ndim == 3:
        pp = policy_phase(int((board != 0).sum()), phases=int(weights["WP"].shape[1]))
        wp = weights["WP"][s, pp].astype(np.int32)
        wo = weights["WO"][s, pp].astype(np.int32)
        wd = weights["WD"][s, pp].astype(np.int32)
        wk = weights["WK"][s, pp].astype(np.int32)
    else:
        wp = weights["WP"][s].astype(np.int32)
        wo = weights["WO"][s].astype(np.int32)
        wd = weights["WD"][s].astype(np.int32)
        wk = weights["WK"][s].astype(np.int32)
    sp_dim = wo.shape[0]
    h_sp = h[:, :, :sp_dim]
    nl = (h @ wp)
    nl += (_sum_offsets(h_sp, ORTH_OFFSETS) @ wo)
    nl += (_sum_offsets(h_sp, DIAG_OFFSETS) @ wd)
    nl += (_sum_offsets(h_sp, KNIGHT_OFFSETS) @ wk)
    scores = (lin * 4 + _trunc_div(nl, 64)).astype(np.int32)
    scores[board != 0] = 0
    return scores
