"""The floating-point model, once quantized, must agree with the integer reference.

Needs PyTorch, so it is not part of CTest. Run with the training environment:
  training/.venv/Scripts/python tests/test_model_export.py
"""
import os
import sys
import unittest

import numpy as np
import torch

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from training import export, intref, patterns
from training.model import OUTPUT_SCALE, POLICY_SCALE, LineNet


def random_boards(count, seed):
    rng = np.random.default_rng(seed)
    boards = np.zeros((count, 15, 15), dtype=np.uint8)
    for index in range(count):
        fill = rng.random()
        boards[index] = np.where(rng.random((15, 15)) < fill, rng.integers(1, 3, (15, 15)), 0)
    return boards, rng.integers(1, 3, count).astype(np.uint8)


class ModelExport(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        torch.manual_seed(7)
        cls.model = LineNet().eval()
        # Untrained outputs are tiny; scale them up so every layer is exercised.
        with torch.no_grad():
            cls.model.mapping[-1].weight *= 6
            cls.model.b1 += 0.1
        cls.boards, cls.sides = random_boards(64, 11)

    def test_pattern_ids_match_numpy(self):
        ids = self.model.board_ids(torch.from_numpy(self.boards)).numpy()
        for board, mine in zip(self.boards, ids):
            self.assertTrue((patterns.board_ids(board) == mine).all())

    def test_table_is_mirror_symmetric(self):
        features, scores = self.model.table()
        cells = self.model.cells.numpy()
        raw = lambda rows: sum(rows[:, i].astype(np.int64) << (2 * i) for i in range(9))
        mirrored = patterns.RAW_TO_ID[raw(cells[:, ::-1])]
        self.assertTrue((mirrored == np.arange(patterns.COUNT)).all())
        self.assertEqual(tuple(features.shape), (patterns.COUNT, intref.DIM))
        self.assertEqual(tuple(scores.shape), (patterns.COUNT, 2))

    def test_symmetry_invariance(self):
        board = torch.from_numpy(self.boards[:8])
        side = torch.from_numpy(self.sides[:8])
        with torch.no_grad():
            logit, policy = self.model(board, side)
            turned, turned_policy = self.model(board.rot90(1, (1, 2)).flip(2), side)
        self.assertTrue(torch.allclose(logit, turned, atol=1e-5))
        expected = policy.reshape(8, 15, 15).rot90(1, (1, 2)).flip(2).reshape(8, -1)
        finite = torch.isfinite(expected)
        self.assertTrue(torch.allclose(expected[finite], turned_policy[finite], atol=1e-4))

    def test_quantized_model_matches_integer_reference(self):
        weights = self.model.quantize()
        export.check(weights)
        self.model.fake_quant = True
        with torch.no_grad():
            logit, policy = self.model(torch.from_numpy(self.boards), torch.from_numpy(self.sides))
        self.model.fake_quant = False
        active = 0
        for index, (board, side) in enumerate(zip(self.boards, self.sides)):
            _, out = intref.evaluate(weights, board, int(side))
            self.assertAlmostEqual(out / OUTPUT_SCALE, logit[index].item(), delta=0.05)
            phase = intref.value_phase(int((board != 0).sum()))
            active += out != int(weights["B3"][side - 1, phase])
            scores = intref.policy(weights, board, int(side)).reshape(-1) / (POLICY_SCALE * 4)
            mine = policy[index].numpy()
            empty = board.reshape(-1) == 0
            if empty.any():
                self.assertLess(np.abs(scores[empty] - mine[empty]).max(), 0.1)
            self.assertTrue(np.isinf(mine[~empty]).all())
        self.assertGreater(active, 32)  # the comparison is not vacuous

    def test_gradients_reach_every_parameter(self):
        model = LineNet()
        for fake_quant in (False, True):
            model.fake_quant = fake_quant
            model.zero_grad()
            logit, policy = model(torch.from_numpy(self.boards[:16]), torch.from_numpy(self.sides[:16]))
            finite = torch.where(torch.isfinite(policy), policy, torch.zeros_like(policy))
            (logit.sum() + finite.sum()).backward()
            for name, parameter in model.named_parameters():
                self.assertIsNotNone(parameter.grad, name)
                self.assertTrue(torch.isfinite(parameter.grad).all(), name)


if __name__ == "__main__":
    unittest.main()
