"""Line patterns: the 9 cells centred on a point along one direction.

Cell states: 0 empty, 1 black, 2 white, 3 off board. raw = sum(cell[i] * 4**i),
cell 0 being four steps back along the direction. A pattern and its mirror
share one entry (canon = min(raw, reverse(raw))). Valid patterns have an
on-board centre and off-board cells only as a run at either end. The compact
id of a pattern is the rank of its canon value among all valid ones.
"""
import numpy as np

SPAN = 9
HALF = 4
RAW_COUNT = 4 ** SPAN
DIRECTIONS = ((0, 1), (1, 0), (1, 1), (1, -1))


def raw_index(cells):
    return sum(int(cell) << (2 * i) for i, cell in enumerate(cells))


def cells_of(raw):
    return [(raw >> (2 * i)) & 3 for i in range(SPAN)]


def reverse(raw):
    return raw_index(cells_of(raw)[::-1])


def is_valid(raw):
    cells = cells_of(raw)
    if cells[HALF] == 3:
        return False
    for side in (cells[:HALF], cells[:HALF:-1]):
        seen = False
        for cell in side:
            if cell != 3:
                seen = True
            elif seen:
                return False
    return True


def _tables():
    raw = np.arange(RAW_COUNT, dtype=np.int64)
    digits = np.stack([(raw >> (2 * i)) & 3 for i in range(SPAN)], axis=1)
    mirrored = sum(digits[:, SPAN - 1 - i] << (2 * i) for i in range(SPAN))
    valid = digits[:, HALF] != 3
    for side in (digits[:, :HALF], digits[:, :HALF:-1]):
        seen = np.zeros(RAW_COUNT, dtype=bool)
        for i in range(HALF):
            valid &= ~(seen & (side[:, i] == 3))
            seen |= side[:, i] != 3
    canon_of = np.minimum(raw, mirrored)
    canon = np.unique(canon_of[valid])
    ids = np.full(RAW_COUNT, -1, dtype=np.int32)
    ids[valid] = np.searchsorted(canon, canon_of[valid])
    return canon.astype(np.int32), ids


CANON, RAW_TO_ID = _tables()
COUNT = len(CANON)


def board_raw(board):
    """Raw pattern index of every (row, col, direction)."""
    board = np.asarray(board)
    size = board.shape[0]
    padded = np.full((size + 2 * HALF, size + 2 * HALF), 3, dtype=np.int64)
    padded[HALF:HALF + size, HALF:HALF + size] = board
    raw = np.zeros((size, size, 4), dtype=np.int64)
    for d, (dr, dc) in enumerate(DIRECTIONS):
        for i in range(SPAN):
            r0, c0 = HALF + (i - HALF) * dr, HALF + (i - HALF) * dc
            raw[:, :, d] += padded[r0:r0 + size, c0:c0 + size] << (2 * i)
    return raw


def board_ids(board):
    return RAW_TO_ID[board_raw(board)]
