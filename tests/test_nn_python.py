"""Pattern indexing and the integer reference inference."""
import os
import random
import sys
import tempfile
import unittest

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from training import export, intref, patterns


def valid(cells):
    return patterns.is_valid(patterns.raw_index(cells))


class Patterns(unittest.TestCase):
    def test_raw_index(self):
        self.assertEqual(patterns.raw_index([0] * 9), 0)
        self.assertEqual(patterns.raw_index([1] + [0] * 8), 1)
        self.assertEqual(patterns.raw_index([0] * 8 + [2]), 2 * 4 ** 8)

    def test_reverse_is_an_involution(self):
        rng = random.Random(1)
        for _ in range(1000):
            raw = rng.randrange(4 ** 9)
            self.assertEqual(patterns.reverse(patterns.reverse(raw)), raw)

    def test_validity(self):
        self.assertFalse(valid([0, 0, 0, 0, 3, 0, 0, 0, 0]))
        self.assertTrue(valid([3, 3, 0, 0, 0, 0, 0, 0, 0]))
        self.assertFalse(valid([3, 0, 3, 0, 0, 0, 0, 0, 0]))
        self.assertFalse(valid([0, 3, 0, 0, 0, 0, 0, 0, 0]))
        self.assertTrue(valid([0, 1, 2, 0, 1, 0, 0, 3, 3]))
        self.assertFalse(valid([0, 1, 2, 0, 1, 0, 3, 0, 3]))

    def test_tables(self):
        self.assertEqual(patterns.COUNT, len(set(patterns.CANON.tolist())))
        self.assertTrue((np.diff(patterns.CANON) > 0).all())
        self.assertEqual(int((patterns.RAW_TO_ID >= 0).sum()),
                         sum(patterns.is_valid(raw) for raw in range(4 ** 9)))
        for raw in range(0, 4 ** 9, 37):
            self.assertEqual(patterns.RAW_TO_ID[raw] >= 0, patterns.is_valid(raw))
            if patterns.is_valid(raw):
                self.assertEqual(patterns.RAW_TO_ID[raw], patterns.RAW_TO_ID[patterns.reverse(raw)])
                self.assertEqual(patterns.CANON[patterns.RAW_TO_ID[raw]], min(raw, patterns.reverse(raw)))

    def test_board_ids(self):
        for size in (9, 15, 19):
            self.assertTrue((patterns.board_ids(np.zeros((size, size), dtype=np.uint8)) >= 0).all())
        raw = patterns.board_raw(np.zeros((15, 15), dtype=np.uint8))
        self.assertEqual(raw[0, 0, 0], patterns.raw_index([3, 3, 3, 3, 0, 0, 0, 0, 0]))
        self.assertEqual(raw[0, 14, 3], patterns.raw_index([3, 3, 3, 3, 0, 0, 0, 0, 0]))
        board = np.zeros((15, 15), dtype=np.uint8)
        board[7, 5], board[7, 9], board[3, 7] = 1, 2, 2
        raw = patterns.board_raw(board)
        self.assertEqual(raw[7, 7, 0], patterns.raw_index([0, 0, 1, 0, 0, 0, 2, 0, 0]))
        self.assertEqual(raw[7, 7, 1], patterns.raw_index([2, 0, 0, 0, 0, 0, 0, 0, 0]))

    def test_transpose_swaps_rows_and_columns(self):
        board = np.random.default_rng(3).integers(0, 3, (15, 15)).astype(np.uint8)
        ids, flipped = patterns.board_ids(board), patterns.board_ids(board.T)
        self.assertTrue((ids[:, :, 0] == flipped[:, :, 1].T).all())
        self.assertTrue((ids[:, :, 2] == flipped[:, :, 2].T).all())


class Reference(unittest.TestCase):
    def setUp(self):
        self.weights = export.random_weights(1)

    def test_evaluate(self):
        rng = np.random.default_rng(5)
        for fill in (0.0, 0.3, 1.0):
            board = np.where(rng.random((15, 15)) < fill, rng.integers(1, 3, (15, 15)), 0).astype(np.uint8)
            for side in (1, 2):
                score, out = intref.evaluate(self.weights, board, side)
                self.assertEqual((score, out), intref.evaluate(self.weights, board, side))
                self.assertLessEqual(abs(score), 1000000)
                self.assertEqual(score, int(out / 8))
        for stone in (1, 2):
            score, _ = intref.evaluate(self.weights, np.full((15, 15), stone, dtype=np.uint8), 1)
            self.assertLessEqual(abs(score), 1000000)

    def test_policy_is_zero_on_stones(self):
        board = np.zeros((15, 15), dtype=np.uint8)
        board[7, 7] = 1
        scores = intref.policy(self.weights, board, 2)
        self.assertEqual(scores.shape, (15, 15))
        self.assertEqual(scores[7, 7], 0)
        self.assertTrue(scores.any())

    def test_round_trip(self):
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "w.npz")
            export.write_npz(self.weights, path)
            loaded = intref.load(path)
            for key in intref.KEYS:
                self.assertTrue((loaded[key] == self.weights[key]).all())
                self.assertEqual(loaded[key].dtype, self.weights[key].dtype)
            export.write_c(loaded, os.path.join(folder, "w.h"), os.path.join(folder, "w.c"))
            with open(os.path.join(folder, "w.h")) as stream:
                header = stream.read()
            self.assertIn(f"#define NN_PATTERNS {patterns.COUNT}", header)
            self.assertIn("extern const int16_t nn_F[NN_PATTERNS][NN_DIM];", header)

    def test_bad_shape_is_rejected(self):
        self.weights["F"] = self.weights["F"][:-1]
        with self.assertRaises(ValueError):
            export.check(self.weights)


if __name__ == "__main__":
    unittest.main()
