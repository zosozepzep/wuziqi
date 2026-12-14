"""Floating-point model of the 128-dim 4-phase dual-scale Mix7 NNUE and its quantization.

The integer inference it must reproduce is defined in training/intref.py:
  - 128-dim per-intersection feature vector via point-wise Clipped-ReLU over 4
    directional 9-cell line patterns (O(33) incremental update in C with AVX2).
  - Dual-scale 4-phase value MLP: 256 -> 96 -> 64 -> 1 per side to move & game phase.
  - Symmetry-preserving spatial policy head (Rapfi Mix7 style):
      linear P + <WP, h[center]> + <WO, sum_orth h[0:32]>
               + <WD, sum_diag h[0:32]> + <WK, sum_knight h[0:32]>.
    Zero extra cost in nn_update; evaluated on demand in nn_policy with AVX2.
"""
import numpy as np
import torch
from torch import nn
from torch.nn import functional as F

from . import patterns
from .intref import (DIM, DIAG_OFFSETS, KNIGHT_OFFSETS, ORTH_OFFSETS,
                     POL_PHASES, SPATIAL_DIM, VAL_H1, VAL_H2, VAL_IN, VAL_PHASES)

FEATURE_SCALE = 1024.0    # F = round(phi * 1024), clamped to [-8192, 8191]
WEIGHT_SCALE = 64.0       # W = round(w * 64)
BIAS_SCALE = 8192.0       # B = round(b * 128 * 64)
POLICY_SCALE = 32.0       # P = round(pi * 32)
OUTPUT_SCALE = 8192.0     # logit = out / 8192


def _ste(value, quantized):
    """Forward the quantized value, backpropagate as if it were the original."""
    return value + (quantized - value).detach()


def _quant(value, scale, low, high, enabled):
    if not enabled:
        return value.clamp(low / scale, high / scale)
    return _ste(value, torch.round(value * scale).clamp(low, high) / scale)


def _make_ring_kernel(offsets):
    kernel = torch.zeros(1, 1, 5, 5)
    for dr, dc in offsets:
        kernel[0, 0, 2 + dr, 2 + dc] = 1.0
    return kernel


class LineNet(nn.Module):
    def __init__(self, dim=DIM, hidden=512, dropout=0.0, val_phases=VAL_PHASES, pol_phases=POL_PHASES):
        super().__init__()
        if dim != DIM:
            raise ValueError(f"the C inference is built for {DIM} features")
        if val_phases not in (4, 6):
            raise ValueError(f"unsupported val_phases={val_phases}; expected 4 or 6")
        if pol_phases not in (1, 4):
            raise ValueError(f"unsupported pol_phases={pol_phases}; expected 1 or 4")
        self.dropout = float(dropout)
        self.val_phases = int(val_phases)
        self.pol_phases = int(pol_phases)
        cells = np.stack([(patterns.CANON.astype(np.int64) >> (2 * i)) & 3 for i in range(patterns.SPAN)], axis=1)
        self.register_buffer("cells", torch.from_numpy(cells))
        self.register_buffer("raw_to_id", torch.from_numpy(patterns.RAW_TO_ID.astype(np.int64)))
        # Fixed 5x5 symmetry-ring kernels for fast depthwise conv on GPU.
        self.register_buffer("k_orth", _make_ring_kernel(ORTH_OFFSETS).repeat(SPATIAL_DIM, 1, 1, 1))
        self.register_buffer("k_diag", _make_ring_kernel(DIAG_OFFSETS).repeat(SPATIAL_DIM, 1, 1, 1))
        self.register_buffer("k_knight", _make_ring_kernel(KNIGHT_OFFSETS).repeat(SPATIAL_DIM, 1, 1, 1))

        self.mapping = nn.Sequential(
            nn.Linear(4 * patterns.SPAN, hidden), nn.ReLU(),
            nn.Linear(hidden, hidden), nn.ReLU(),
            nn.Linear(hidden, hidden), nn.ReLU(),
            nn.Linear(hidden, dim + 2))
        # Index 0: black to move, 1: white to move; Value & Policy split across game phases.
        if self.pol_phases > 1:
            self.wp = nn.Parameter(torch.empty(2, self.pol_phases, dim))
            self.wo = nn.Parameter(torch.empty(2, self.pol_phases, SPATIAL_DIM))
            self.wd = nn.Parameter(torch.empty(2, self.pol_phases, SPATIAL_DIM))
            self.wk = nn.Parameter(torch.empty(2, self.pol_phases, SPATIAL_DIM))
        else:
            self.wp = nn.Parameter(torch.empty(2, dim))
            self.wo = nn.Parameter(torch.empty(2, SPATIAL_DIM))
            self.wd = nn.Parameter(torch.empty(2, SPATIAL_DIM))
            self.wk = nn.Parameter(torch.empty(2, SPATIAL_DIM))
        self.w1 = nn.Parameter(torch.empty(2, self.val_phases, VAL_H1, VAL_IN))
        self.w2 = nn.Parameter(torch.empty(2, self.val_phases, VAL_H2, VAL_H1))
        self.w3 = nn.Parameter(torch.empty(2, self.val_phases, VAL_H2))
        self.b1 = nn.Parameter(torch.zeros(2, self.val_phases, VAL_H1))
        self.b2 = nn.Parameter(torch.zeros(2, self.val_phases, VAL_H2))
        self.b3 = nn.Parameter(torch.zeros(2, self.val_phases))
        for weight, fan in ((self.wp, dim), (self.wo, SPATIAL_DIM * 4),
                            (self.wd, SPATIAL_DIM * 4), (self.wk, SPATIAL_DIM * 8),
                            (self.w1, VAL_IN), (self.w2, VAL_H1), (self.w3, VAL_H2)):
            nn.init.uniform_(weight, -fan ** -0.5, fan ** -0.5)
        self.fake_quant = False

    def table(self):
        """(features [COUNT, DIM], move scores [COUNT, 2]) as trained, before quantization."""
        one_hot = F.one_hot(self.cells, 4).float()
        forward = self.mapping(one_hot.flatten(1))
        backward = self.mapping(one_hot.flip(1).flatten(1))
        out = (forward + backward) / 2
        return out[:, :DIM] / 4.0, out[:, DIM:]

    def quantized_table(self):
        features, scores = self.table()
        return (_quant(features, FEATURE_SCALE, -8192, 8191, self.fake_quant),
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
            return total.clamp(0.0, 127.0 / 128.0)
        return _ste(total.clamp(0.0, 127.0 / 128.0),
                    torch.floor(total * 128.0 + 1e-4).clamp(0.0, 127.0) / 128.0)

    def forward(self, board, side):
        """board [B, size, size] of 0/1/2, side [B] of 1/2 (to move).
        Returns the win logit of the side to move [B] and move logits [B, size*size]."""
        batch, h_size, w_size = board.shape[0], board.shape[1], board.shape[2]
        s = (side.long() - 1)
        ids = self.board_ids(board)  # [B, H, W, 4]
        features, scores = self.quantized_table()
        flat_ids = ids.reshape(-1, 4)
        cell_sum = F.embedding_bag(flat_ids, features, mode="sum").reshape(batch, h_size, w_size, DIM)
        if self.fake_quant:
            h = _ste(cell_sum.clamp(0.0, 127.0 / 128.0),
                     torch.floor(cell_sum * 128.0 + 1e-4).clamp(0.0, 127.0) / 128.0)
        else:
            h = cell_sum.clamp(0.0, 127.0 / 128.0)

        # Value head: dual-scale (acc/16 + acc/256) routed to 4- or 6-phase MLPs (384 -> 128 -> 64 -> 1).
        mc = (board != 0).sum(dim=(1, 2))
        if self.val_phases == 6:
            p = (mc > 12).long() + (mc > 22).long() + (mc > 34).long() + (mc > 48).long() + (mc > 68).long()
        else:
            p = (mc > 16).long() + (mc > 32).long() + (mc > 56).long()
        acc = h.sum(dim=(1, 2))
        scaled_lo = acc / 16.0
        scaled_hi = acc / 256.0
        if self.fake_quant:
            x0_lo = _ste(scaled_lo.clamp(0.0, 127.0 / 128.0),
                         torch.floor(scaled_lo * 128.0 + 1e-4).clamp(0.0, 127.0) / 128.0)
            x0_hi = _ste(scaled_hi.clamp(0.0, 127.0 / 128.0),
                         torch.floor(scaled_hi * 128.0 + 1e-4).clamp(0.0, 127.0) / 128.0)
        else:
            x0_lo = scaled_lo.clamp(0.0, 127.0 / 128.0)
            x0_hi = scaled_hi.clamp(0.0, 127.0 / 128.0)
        x0 = torch.cat((x0_lo, x0_hi), dim=1)
        hidden = self._layer(self.w1[s, p], self.b1[s, p], x0)
        if self.dropout > 0.0 and self.training and not self.fake_quant:
            hidden = F.dropout(hidden, p=self.dropout, training=True)
        hidden = self._layer(self.w2[s, p], self.b2[s, p], hidden)
        if self.dropout > 0.0 and self.training and not self.fake_quant:
            hidden = F.dropout(hidden, p=self.dropout, training=True)
        w3 = _quant(self.w3, WEIGHT_SCALE, -128, 127, self.fake_quant)[s, p]
        b3 = _quant(self.b3, BIAS_SCALE, -2 ** 31, 2 ** 31 - 1, self.fake_quant)[s, p]
        logit = (w3 * hidden).sum(1) + b3

        # Spatial-mixing policy head: P + <WP, h> + <WO, orth> + <WD, diag> + <WK, knight>.
        lin_both = F.embedding_bag(flat_ids, scores, mode="sum").reshape(batch, -1, 2)
        lin_policy = lin_both[:, :, 0] * (s == 0).unsqueeze(1) + lin_both[:, :, 1] * (s == 1).unsqueeze(1)

        if self.pol_phases == 4:
            pp = (mc > 16).long() + (mc > 32).long() + (mc > 56).long()
            wp = _quant(self.wp, WEIGHT_SCALE, -128, 127, self.fake_quant)[s, pp]
            wo = _quant(self.wo, WEIGHT_SCALE, -128, 127, self.fake_quant)[s, pp]
            wd = _quant(self.wd, WEIGHT_SCALE, -128, 127, self.fake_quant)[s, pp]
            wk = _quant(self.wk, WEIGHT_SCALE, -128, 127, self.fake_quant)[s, pp]
        else:
            wp = _quant(self.wp, WEIGHT_SCALE, -128, 127, self.fake_quant)[s]
            wo = _quant(self.wo, WEIGHT_SCALE, -128, 127, self.fake_quant)[s]
            wd = _quant(self.wd, WEIGHT_SCALE, -128, 127, self.fake_quant)[s]
            wk = _quant(self.wk, WEIGHT_SCALE, -128, 127, self.fake_quant)[s]

        nl_policy = torch.einsum("bmk,bk->bm", h.reshape(batch, -1, DIM), wp)
        # Depthwise 5x5 ring sums on the first SPATIAL_DIM channels (NCHW layout).
        h_sp = h[:, :, :, :SPATIAL_DIM].permute(0, 3, 1, 2).contiguous()
        s_orth = F.conv2d(h_sp, self.k_orth.to(h_sp.dtype), padding=2, groups=SPATIAL_DIM)
        s_diag = F.conv2d(h_sp, self.k_diag.to(h_sp.dtype), padding=2, groups=SPATIAL_DIM)
        s_knight = F.conv2d(h_sp, self.k_knight.to(h_sp.dtype), padding=2, groups=SPATIAL_DIM)

        nl_policy = nl_policy + torch.einsum("bchw,bc->bhw", s_orth, wo).reshape(batch, -1)
        nl_policy = nl_policy + torch.einsum("bchw,bc->bhw", s_diag, wd).reshape(batch, -1)
        nl_policy = nl_policy + torch.einsum("bchw,bc->bhw", s_knight, wk).reshape(batch, -1)

        policy = lin_policy + nl_policy
        policy = policy.masked_fill(board.reshape(batch, -1) != 0, float("-inf"))
        return logit, policy

    @torch.no_grad()
    def quantize(self):
        """Integer weights in the layout of training/export.py."""
        def integer(value, scale, dtype, low=None, high=None):
            info = np.iinfo(dtype)
            lo = info.min if low is None else low
            hi = info.max if high is None else high
            return torch.round(value.double() * scale).clamp(lo, hi).cpu().numpy().astype(dtype)

        features, scores = self.table()
        return {"F": integer(features, FEATURE_SCALE, np.int16, -8192, 8191),
                "P": integer(scores.t().contiguous(), POLICY_SCALE, np.int16),
                "WP": integer(self.wp, WEIGHT_SCALE, np.int8),
                "WO": integer(self.wo, WEIGHT_SCALE, np.int8),
                "WD": integer(self.wd, WEIGHT_SCALE, np.int8),
                "WK": integer(self.wk, WEIGHT_SCALE, np.int8),
                "W1": integer(self.w1, WEIGHT_SCALE, np.int8), "B1": integer(self.b1, BIAS_SCALE, np.int32),
                "W2": integer(self.w2, WEIGHT_SCALE, np.int8), "B2": integer(self.b2, BIAS_SCALE, np.int32),
                "W3": integer(self.w3, WEIGHT_SCALE, np.int8), "B3": integer(self.b3, BIAS_SCALE, np.int32)}
