"""Train the line-pattern network on labelled positions and export integer weights.

Targets: the value head learns a mix of the game result and the teacher's
evaluation; the move head learns the teacher's move.
"""
import argparse
import hashlib
import json
import math
import time
from contextlib import contextmanager
from pathlib import Path

import numpy as np
import torch
from torch.nn import functional as F

from . import export
from .model import LineNet

EVAL_SCALE = 200.0  # teacher evaluation -> win probability: sigmoid(eval / 200)


def _build_d4_tables(size=15, device="cpu"):
    """Construct D4 symmetry lookup tables: src_for_new[8, N] and new_for_src[8, N]."""
    n = size * size
    src_for_new = np.empty((8, n), dtype=np.int64)
    new_for_src = np.empty((8, n), dtype=np.int64)
    for t in range(8):
        flip = t >= 4
        rot = t & 3
        for r in range(size):
            for c in range(size):
                nr, nc = r, (size - 1 - c) if flip else c
                for _ in range(rot):
                    nr, nc = nc, size - 1 - nr
                old_idx = r * size + c
                new_idx = nr * size + nc
                src_for_new[t, new_idx] = old_idx
                new_for_src[t, old_idx] = new_idx
    return torch.from_numpy(src_for_new).to(device), torch.from_numpy(new_for_src).to(device)


MAX_TOPK = 5


def apply_d4(board, move, sym, src_for_new, new_for_src, top_moves=None):
    """Apply per-sample D4 symmetry indices sym [B] in 0..7 to board [B, H, W], move [B],
    and optional top_moves [B, K] (preserving -1 padding)."""
    batch, h, w = board.shape
    flat = board.reshape(batch, h * w)
    aug_board = torch.gather(flat, 1, src_for_new[sym]).reshape(batch, h, w)
    aug_move = new_for_src[sym, move]
    if top_moves is None:
        return aug_board, aug_move
    valid = top_moves >= 0
    safe_tm = top_moves.clamp(min=0)
    mapped = new_for_src[sym.unsqueeze(1), safe_tm]
    aug_top = torch.where(valid, mapped, top_moves)
    return aug_board, aug_move, aug_top


def load(paths, device):
    """Concatenate data sets; each keeps its own train/validation split.
    Automatically pads legacy single-PV datasets with top_count=1 so single-PV and
    Multi-PV datasets can be freely mixed."""
    base_keys = ("board", "side", "move", "result", "eval", "split")
    parts = {key: [] for key in base_keys + ("top_moves", "top_evals", "top_count")}
    for path in paths:
        with np.load(path) as data:
            for key in base_keys:
                parts[key].append(data[key])
            n = len(data["move"])
            if "top_moves" in data.files and "top_evals" in data.files and "top_count" in data.files:
                parts["top_moves"].append(data["top_moves"])
                parts["top_evals"].append(data["top_evals"])
                parts["top_count"].append(data["top_count"])
            else:
                tm = np.full((n, MAX_TOPK), -1, dtype=np.int16)
                te = np.full((n, MAX_TOPK), -32000, dtype=np.int16)
                tm[:, 0] = data["move"]
                te[:, 0] = data["eval"]
                parts["top_moves"].append(tm)
                parts["top_evals"].append(te)
                parts["top_count"].append(np.ones(n, dtype=np.uint8))
    return {key: torch.from_numpy(np.concatenate(value)).to(device) for key, value in parts.items()}


def losses(model, data, index, result_weight, d4_tables=None, generator=None,
           soft_policy_alpha=0.0, soft_policy_temp=120.0, late_weight=1.0):
    board = data["board"][index]
    move = data["move"][index].long()
    use_soft = soft_policy_alpha > 0.0 and "top_moves" in data
    top_moves = data["top_moves"][index].long() if use_soft else None
    if d4_tables is not None:
        sym = torch.randint(0, 8, (len(index),), device=board.device, generator=generator)
        if use_soft:
            board, move, top_moves = apply_d4(board, move, sym, d4_tables[0], d4_tables[1], top_moves)
        else:
            board, move = apply_d4(board, move, sym, d4_tables[0], d4_tables[1])
    logit, policy = model(board, data["side"][index])
    with torch.amp.autocast("cuda", enabled=False):
        logit_f = logit.float()
        policy_f = policy.float()
        result = data["result"][index].float()
        teacher = torch.sigmoid(data["eval"][index].float() / EVAL_SCALE)
        target = result_weight * result + (1 - result_weight) * teacher
        val_vec = F.binary_cross_entropy_with_logits(logit_f, target, reduction="none")
        pol_hard = F.cross_entropy(policy_f, move, reduction="none")
        if use_soft:
            top_evals = data["top_evals"][index].float()
            top_count = data["top_count"][index]
            valid = top_moves >= 0
            # Zero out clearly losing mate blunders (<= -20000) when the best move is not a forced loss.
            best_not_mate_loss = (top_evals[:, :1] > -20000.0)
            valid = valid & (~(best_not_mate_loss & (top_evals <= -20000.0)))
            valid[:, 0] = True
            masked_eval = top_evals.masked_fill(~valid, -1e9)
            row_max = masked_eval.max(dim=1, keepdim=True).values
            rel_eval = (masked_eval - row_max) / max(1.0, float(soft_policy_temp))
            rel_eval = rel_eval.masked_fill(~valid, -1e9)
            q = torch.softmax(rel_eval, dim=1)
            log_p = F.log_softmax(policy_f, dim=1)
            gathered_log_p = torch.gather(log_p, 1, top_moves.clamp(min=0))
            soft_terms = torch.where(valid, -q * gathered_log_p, torch.zeros_like(q))
            soft_ce = soft_terms.sum(dim=1)
            has_multi = top_count > 1
            pol_vec = torch.where(has_multi, soft_policy_alpha * soft_ce + (1.0 - soft_policy_alpha) * pol_hard, pol_hard)
        else:
            pol_vec = pol_hard
        if late_weight != 1.0:
            mc = (board != 0).sum(dim=(1, 2))
            w = torch.where(mc > 32, torch.full_like(val_vec, float(late_weight)), torch.ones_like(val_vec))
            w = w / w.mean().clamp(min=1e-6)
            val_loss = (val_vec * w).mean()
            pol_loss = (pol_vec * w).mean()
        else:
            val_loss = val_vec.mean()
            pol_loss = pol_vec.mean()
    return (val_loss, pol_loss, logit_f, policy_f, result, move)


@torch.no_grad()
def validate(model, data, index, result_weight, batch):
    totals = {"value_loss": 0.0, "policy_loss": 0.0, "top1": 0.0, "result_agreement": 0.0}
    for start in range(0, len(index), batch):
        part = index[start:start + batch]
        value_loss, policy_loss, logit, policy, result, move = losses(model, data, part, result_weight)
        totals["value_loss"] += value_loss.item() * len(part)
        totals["policy_loss"] += policy_loss.item() * len(part)
        totals["top1"] += (policy.argmax(1) == move).sum().item()
        totals["result_agreement"] += ((logit > 0) == (result > 0.5)).sum().item()
    return {key: round(value / max(1, len(index)), 5) for key, value in totals.items()}


class EmaWeights:
    """Exponential moving average of trainable parameters (zero inference overhead)."""

    def __init__(self, model, decay):
        self.decay = float(decay)
        self.steps = 0
        self.shadow = {}
        self.reset(model)

    @torch.no_grad()
    def reset(self, model):
        self.steps = 0
        self.shadow = {k: v.detach().float().clone() for k, v in model.named_parameters()}

    @torch.no_grad()
    def update(self, model):
        self.steps += 1
        d = min(self.decay, (1.0 + self.steps) / (10.0 + self.steps))
        for k, v in model.named_parameters():
            self.shadow[k].mul_(d).add_(v.detach().float(), alpha=1.0 - d)

    @contextmanager
    def apply(self, model):
        backup = {k: v.detach().clone() for k, v in model.named_parameters()}
        with torch.no_grad():
            for k, v in model.named_parameters():
                v.copy_(self.shadow[k].to(dtype=v.dtype, device=v.device))
        try:
            yield
        finally:
            with torch.no_grad():
                for k, v in model.named_parameters():
                    v.copy_(backup[k])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", required=True, nargs="+")
    parser.add_argument("--out", required=True)
    parser.add_argument("--epochs", type=int, default=30)
    parser.add_argument("--quant-epochs", type=int, default=4, help="final epochs trained through the quantizer")
    parser.add_argument("--batch", type=int, default=1024)
    parser.add_argument("--lr", type=float, default=1e-3)
    parser.add_argument("--weight-decay", type=float, default=0.0)
    parser.add_argument("--result-weight", type=float, default=0.5)
    parser.add_argument("--value-weight", type=float, default=1.0,
                        help="loss multiplier for value_loss relative to policy_loss")
    parser.add_argument("--hidden", type=int, default=256)
    parser.add_argument("--val-phases", type=int, default=6, choices=(4, 6))
    parser.add_argument("--pol-phases", type=int, default=4, choices=(1, 4))
    parser.add_argument("--dropout", type=float, default=0.0, help="value MLP dropout during FP training")
    parser.add_argument("--ema-decay", type=float, default=0.0, help="EMA weight decay (0 disables EMA)")
    parser.add_argument("--qat-lr-scale", type=float, default=0.12, help="QAT initial lr multiplier relative to --lr")
    parser.add_argument("--soft-policy-alpha", type=float, default=0.0,
                        help="blend weight for Multi-PV soft policy KL loss on samples with top_count > 1")
    parser.add_argument("--soft-policy-temp", type=float, default=120.0,
                        help="temperature in centipawn-like Rapfi eval units for Multi-PV soft policy")
    parser.add_argument("--late-weight", type=float, default=1.0,
                        help="sample loss multiplier for mid/late-game positions (move_count > 32)")
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--d4-aug", action="store_true", help="random 8-fold D4 board symmetry augmentation during training")
    parser.add_argument("--amp", action="store_true", help="use bfloat16 autocast on CUDA during non-QAT epochs")
    parser.add_argument("--limit", type=int, default=0, help="use only the first N samples (smoke runs)")
    parser.add_argument("--device", default="cuda" if torch.cuda.is_available() else "cpu")
    args = parser.parse_args()

    torch.manual_seed(args.seed)
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    data = load(args.data, args.device)
    everything = torch.arange(len(data["move"]), device=args.device)
    if args.limit:
        everything = everything[:args.limit]
    train = everything[data["split"][everything] == 0]
    held = everything[data["split"][everything] == 1]
    model = LineNet(hidden=args.hidden, dropout=args.dropout,
                    val_phases=args.val_phases, pol_phases=args.pol_phases).to(args.device)
    ema = EmaWeights(model, args.ema_decay) if args.ema_decay > 0.0 else None
    d4_tables = _build_d4_tables(int(data["board"].shape[-1]), args.device) if args.d4_aug else None
    optimizer = torch.optim.AdamW(model.parameters(), lr=args.lr, weight_decay=args.weight_decay)
    steps = max(1, (args.epochs - args.quant_epochs) * math.ceil(len(train) / args.batch))
    schedule = torch.optim.lr_scheduler.OneCycleLR(optimizer, max_lr=args.lr, total_steps=steps, pct_start=0.05)
    qat_optimizer = None
    qat_schedule = None
    config = dict(vars(args), train_samples=len(train), validation_samples=len(held),
                  data_sha256={Path(path).name: hashlib.sha256(Path(path).read_bytes()).hexdigest()
                               for path in args.data},
                  torch=torch.__version__,
                  gpu=torch.cuda.get_device_name(0) if args.device.startswith("cuda") else "none")
    (out / "config.json").write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")
    generator = torch.Generator(device=args.device).manual_seed(args.seed)
    started = time.time()
    best_fp_score = float("inf")
    best_fp_epoch = 0
    best_fp_state = None
    best_qat_score = float("inf")
    best_qat_epoch = 0
    best_qat_state = None
    fp_epochs = max(0, args.epochs - args.quant_epochs)
    with open(out / "log.jsonl", "w", encoding="utf-8") as log:
        for epoch in range(args.epochs):
            entering_qat = (epoch == fp_epochs and args.quant_epochs > 0)
            if entering_qat:
                if best_fp_state is not None:
                    model.load_state_dict({k: v.to(args.device) for k, v in best_fp_state.items()})
                    if ema is not None:
                        ema.reset(model)
                    print(f"loaded best FP checkpoint from epoch {best_fp_epoch} (val_score={best_fp_score:.5f}) for QAT", flush=True)
                qat_lr = args.lr * args.qat_lr_scale
                qat_optimizer = torch.optim.AdamW(model.parameters(), lr=qat_lr, weight_decay=args.weight_decay)
                qat_steps = max(1, args.quant_epochs * math.ceil(len(train) / args.batch))
                qat_schedule = torch.optim.lr_scheduler.CosineAnnealingLR(qat_optimizer, T_max=qat_steps, eta_min=args.lr * 0.005)
            model.fake_quant = epoch >= fp_epochs
            active_opt = qat_optimizer if model.fake_quant and qat_optimizer is not None else optimizer
            active_sched = qat_schedule if model.fake_quant and qat_schedule is not None else schedule
            use_amp = bool(args.amp and args.device.startswith("cuda") and not model.fake_quant)
            model.train()
            order = train[torch.randperm(len(train), device=args.device, generator=generator)]
            sums = [0.0, 0.0]
            for start in range(0, len(order), args.batch):
                part = order[start:start + args.batch]
                active_opt.zero_grad(set_to_none=True)
                with torch.amp.autocast("cuda", dtype=torch.bfloat16, enabled=use_amp):
                    value_loss, policy_loss = losses(
                        model, data, part, args.result_weight,
                        d4_tables=d4_tables, generator=generator,
                        soft_policy_alpha=args.soft_policy_alpha,
                        soft_policy_temp=args.soft_policy_temp,
                        late_weight=args.late_weight)[:2]
                    total_loss = args.value_weight * value_loss + policy_loss
                if not torch.isfinite(total_loss):
                    raise RuntimeError(f"Non-finite loss at epoch {epoch + 1}: val={value_loss.item()} pol={policy_loss.item()}")
                total_loss.backward()
                active_opt.step()
                active_sched.step()
                if ema is not None:
                    ema.update(model)
                sums[0] += value_loss.item() * len(part)
                sums[1] += policy_loss.item() * len(part)
            model.eval()
            if ema is not None:
                with ema.apply(model):
                    val_metrics = validate(model, data, held, args.result_weight, 4096)
                    val_score = args.value_weight * val_metrics["value_loss"] + val_metrics["policy_loss"]
                    is_best = False
                    if not model.fake_quant:
                        if val_score < best_fp_score:
                            best_fp_score = val_score
                            best_fp_epoch = epoch + 1
                            best_fp_state = {k: v.detach().cpu().clone() for k, v in model.state_dict().items()}
                            is_best = True
                    else:
                        if val_score < best_qat_score:
                            best_qat_score = val_score
                            best_qat_epoch = epoch + 1
                            best_qat_state = {k: v.detach().cpu().clone() for k, v in model.state_dict().items()}
                            is_best = True
            else:
                val_metrics = validate(model, data, held, args.result_weight, 4096)
                val_score = args.value_weight * val_metrics["value_loss"] + val_metrics["policy_loss"]
                is_best = False
                if not model.fake_quant:
                    if val_score < best_fp_score:
                        best_fp_score = val_score
                        best_fp_epoch = epoch + 1
                        best_fp_state = {k: v.detach().cpu().clone() for k, v in model.state_dict().items()}
                        is_best = True
                else:
                    if val_score < best_qat_score:
                        best_qat_score = val_score
                        best_qat_epoch = epoch + 1
                        best_qat_state = {k: v.detach().cpu().clone() for k, v in model.state_dict().items()}
                        is_best = True
            row = {"epoch": epoch + 1, "fake_quant": model.fake_quant, "best": is_best,
                   "train_value_loss": round(sums[0] / len(train), 5),
                   "train_policy_loss": round(sums[1] / len(train), 5),
                   **{"val_" + key: value for key, value in val_metrics.items()},
                   "val_score": round(val_score, 5),
                   "seconds": round(time.time() - started, 1)}
            log.write(json.dumps(row) + "\n")
            log.flush()
            print(json.dumps(row), flush=True)
    if best_qat_state is not None:
        model.load_state_dict({k: v.to(args.device) for k, v in best_qat_state.items()})
        print(f"selected best QAT checkpoint from epoch {best_qat_epoch} (val_score={best_qat_score:.5f})", flush=True)
    elif best_fp_state is not None:
        model.load_state_dict({k: v.to(args.device) for k, v in best_fp_state.items()})
        print(f"selected best FP checkpoint from epoch {best_fp_epoch} (val_score={best_fp_score:.5f})", flush=True)
    model.eval()
    model.fake_quant = True
    final = validate(model, data, held, args.result_weight, 4096)
    final["best_fp_epoch"] = best_fp_epoch
    final["best_qat_epoch"] = best_qat_epoch
    (out / "final.json").write_text(json.dumps(final, indent=2) + "\n", encoding="utf-8")
    torch.save(model.state_dict(), out / "model.pt")
    export.write_npz(model.quantize(), out / "weights.npz")
    print("quantized validation:", json.dumps(final))


if __name__ == "__main__":
    main()
