"""Floating-point model of the line-pattern network and its quantization.

The integer inference it must reproduce is defined in training/intref.py.
A small mapping network turns the 9 cells of a line pattern into its feature
vector (32 numbers) and two move scores (black to move, white to move), so
rare patterns share statistics with similar ones. After training the mapping
is evaluated once for every pattern and stored as a table.

The network is invariant under the eight board symmetries by construction
(directions are permuted and a mirrored pattern shares its entry), so
training needs no symmetry augmentation.
"""
import numpy as np
import torch
from torch import nn
from torch.nn import functional as F

from . import patterns

DIM = 32
FEATURE_SCALE = 32768.0   # F = round(phi * 32768)
WEIGHT_SCALE = 64.0       # W = round(w * 64)
BIAS_SCALE = 8128.0       # B = round(b * 127 * 64)
POLICY_SCALE = 32.0       # P = round(pi * 32)
OUTPUT_SCALE = 8128.0     # logit = out / 8128


def _ste(value, quantized):
    """Forward the quantized value, backpropagate as if it were the original."""
    return value + (quantized - value).detach()


def _quant(value, scale, low, high, enabled):
    if not enabled:
        return value.clamp(low / scale, high / scale)
    return _ste(value, torch.round(value * scale).clamp(low, high) / scale)


class LineNet(nn.Module):
    def __init__(self, dim=DIM, hidden=256):
        super().__init__()
        if dim != DIM:
            raise ValueError("the C inference is built for 32 features")
        cells = np.stack([(patterns.CANON.astype(np.int64) >> (2 * i)) & 3 for i in range(patterns.SPAN)], axis=1)
        self.register_buffer("cells", torch.from_numpy(cells))
        self.register_buffer("raw_to_id", torch.from_numpy(patterns.RAW_TO_ID.astype(np.int64)))
        self.mapping = nn.Sequential(
            nn.Linear(4 * patterns.SPAN, hidden), nn.ReLU(),
            nn.Linear(hidden, hidden), nn.ReLU(),
            nn.Linear(hidden, hidden), nn.ReLU(),
            nn.Linear(hidden, dim + 2))
        # Index 0: black to move, 1: white to move.
        self.w1 = nn.Parameter(torch.empty(2, dim, dim))
        self.w2 = nn.Parameter(torch.empty(2, dim, dim))
        self.w3 = nn.Parameter(torch.empty(2, dim))
        self.b1 = nn.Parameter(torch.zeros(2, dim))
        self.b2 = nn.Parameter(torch.zeros(2, dim))
        self.b3 = nn.Parameter(torch.zeros(2))
        for weight in (self.w1, self.w2, self.w3):
            nn.init.uniform_(weight, -dim ** -0.5, dim ** -0.5)
        self.fake_quant = False

    def table(self):
        """(features [COUNT, 32], move scores [COUNT, 2]) as trained, before quantization."""
        one_hot = F.one_hot(self.cells, 4).float()
        forward = self.mapping(one_hot.flatten(1))
        backward = self.mapping(one_hot.flip(1).flatten(1))
        out = (forward + backward) / 2
        return out[:, :DIM] / 128, out[:, DIM:]

    def quantized_table(self):
        features, scores = self.table()
        return (_quant(features, FEATURE_SCALE, -32768, 32767, self.fake_quant),
                _quant(scores, POLICY_SCALE, -32768, 32767, self.fake_quant))

    def board_ids(self, board):
        """Pattern id of every point and direction: [B, size, size, 4]."""
        size, half = board.shape[-1], patterns.HALF
        padded = F.pad(board.long(), (half, half, half, half), value=3)
        raw = []
        for dr, dc in patterns.DIRECTIONS:
            total = 0
            for i in range(patterns.SPAN):
                r0, c0 = half + (i - half) * dr, half + (i - half) * dc
                total = total + (padded[:, r0:r0 + size, c0:c0 + size] << (2 * i))
            raw.append(total)
        return self.raw_to_id[torch.stack(raw, dim=-1)]

    def _layer(self, weight, bias, hidden):
        weight = _quant(weight, WEIGHT_SCALE, -128, 127, self.fake_quant)
        bias = _quant(bias, BIAS_SCALE, -2 ** 31, 2 ** 31 - 1, self.fake_quant)
        total = torch.einsum("bjk,bk->bj", weight, hidden) + bias
        if not self.fake_quant:
            return total.clamp(0, 1)
        return _ste(total.clamp(0, 1), torch.floor(total * 127 + 1e-4).clamp(0, 127) / 127)

    def forward(self, board, side):
        """board [B, size, size] of 0/1/2, side [B] of 1/2 (to move).
        Returns the win logit of the side to move [B] and move logits [B, size*size]."""
        batch = board.shape[0]
        s = (side.long() - 1)
        ids = self.board_ids(board).reshape(batch, -1)
        features, scores = self.quantized_table()
        acc = F.embedding_bag(ids, features, mode="sum")
        if self.fake_quant:
            hidden = _ste((acc * 128 / 127).clamp(0, 1), torch.floor(acc * 128 + 1e-4).clamp(0, 127) / 127)
        else:
            hidden = (acc * 128 / 127).clamp(0, 1)
        hidden = self._layer(self.w1[s], self.b1[s], hidden)
        hidden = self._layer(self.w2[s], self.b2[s], hidden)
        w3 = _quant(self.w3, WEIGHT_SCALE, -128, 127, self.fake_quant)[s]
        b3 = _quant(self.b3, BIAS_SCALE, -2 ** 31, 2 ** 31 - 1, self.fake_quant)[s]
        logit = (w3 * hidden).sum(1) + b3
        mine = scores[:, 0][ids] * (s == 0).unsqueeze(1) + scores[:, 1][ids] * (s == 1).unsqueeze(1)
        policy = mine.reshape(batch, -1, 4).sum(2)
        policy = policy.masked_fill(board.reshape(batch, -1) != 0, float("-inf"))
        return logit, policy

    @torch.no_grad()
    def quantize(self):
        """Integer weights in the layout of training/export.py."""
        def integer(value, scale, dtype):
            info = np.iinfo(dtype)
            return torch.round(value.double() * scale).clamp(info.min, info.max).cpu().numpy().astype(dtype)

        features, scores = self.table()
        return {"F": integer(features, FEATURE_SCALE, np.int16),
                "P": integer(scores.t().contiguous(), POLICY_SCALE, np.int16),
                "W1": integer(self.w1, WEIGHT_SCALE, np.int8), "B1": integer(self.b1, BIAS_SCALE, np.int32),
                "W2": integer(self.w2, WEIGHT_SCALE, np.int8), "B2": integer(self.b2, BIAS_SCALE, np.int32),
                "W3": integer(self.w3, WEIGHT_SCALE, np.int8), "B3": integer(self.b3, BIAS_SCALE, np.int32)}
