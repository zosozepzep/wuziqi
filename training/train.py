"""Train the line-pattern network on labelled positions and export integer weights.

Targets: the value head learns a mix of the game result and the teacher's
evaluation; the move head learns the teacher's move.
"""
import argparse
import hashlib
import json
import math
import time
from pathlib import Path

import numpy as np
import torch
from torch.nn import functional as F

from . import export
from .model import LineNet

EVAL_SCALE = 200.0  # teacher evaluation -> win probability: sigmoid(eval / 200)


def load(paths, device):
    """Concatenate data sets; each keeps its own train/validation split."""
    keys = ("board", "side", "move", "result", "eval", "split")
    parts = {key: [] for key in keys}
    for path in paths:
        with np.load(path) as data:
            for key in keys:
                parts[key].append(data[key])
    return {key: torch.from_numpy(np.concatenate(value)).to(device) for key, value in parts.items()}


def losses(model, data, index, result_weight):
    logit, policy = model(data["board"][index], data["side"][index])
    result = data["result"][index].float()
    teacher = torch.sigmoid(data["eval"][index].float() / EVAL_SCALE)
    target = result_weight * result + (1 - result_weight) * teacher
    move = data["move"][index].long()
    return (F.binary_cross_entropy_with_logits(logit, target), F.cross_entropy(policy, move),
            logit, policy, result, move)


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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", required=True, nargs="+")
    parser.add_argument("--out", required=True)
    parser.add_argument("--epochs", type=int, default=30)
    parser.add_argument("--quant-epochs", type=int, default=4, help="final epochs trained through the quantizer")
    parser.add_argument("--batch", type=int, default=1024)
    parser.add_argument("--lr", type=float, default=1e-3)
    parser.add_argument("--result-weight", type=float, default=0.5)
    parser.add_argument("--hidden", type=int, default=256)
    parser.add_argument("--seed", type=int, default=1)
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
    model = LineNet(hidden=args.hidden).to(args.device)
    optimizer = torch.optim.AdamW(model.parameters(), lr=args.lr, weight_decay=0.0)
    steps = args.epochs * math.ceil(len(train) / args.batch)
    schedule = torch.optim.lr_scheduler.OneCycleLR(optimizer, max_lr=args.lr, total_steps=steps, pct_start=0.05)
    config = dict(vars(args), train_samples=len(train), validation_samples=len(held),
                  data_sha256={Path(path).name: hashlib.sha256(Path(path).read_bytes()).hexdigest()
                               for path in args.data},
                  torch=torch.__version__,
                  gpu=torch.cuda.get_device_name(0) if args.device.startswith("cuda") else "none")
    (out / "config.json").write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")
    generator = torch.Generator(device=args.device).manual_seed(args.seed)
    started = time.time()
    with open(out / "log.jsonl", "w", encoding="utf-8") as log:
        for epoch in range(args.epochs):
            model.fake_quant = epoch >= args.epochs - args.quant_epochs
            model.train()
            order = train[torch.randperm(len(train), device=args.device, generator=generator)]
            sums = [0.0, 0.0]
            for start in range(0, len(order), args.batch):
                part = order[start:start + args.batch]
                value_loss, policy_loss = losses(model, data, part, args.result_weight)[:2]
                optimizer.zero_grad(set_to_none=True)
                (value_loss + policy_loss).backward()
                optimizer.step()
                schedule.step()
                sums[0] += value_loss.item() * len(part)
                sums[1] += policy_loss.item() * len(part)
            model.eval()
            row = {"epoch": epoch + 1, "fake_quant": model.fake_quant,
                   "train_value_loss": round(sums[0] / len(train), 5),
                   "train_policy_loss": round(sums[1] / len(train), 5),
                   **{"val_" + key: value for key, value in
                      validate(model, data, held, args.result_weight, 4096).items()},
                   "seconds": round(time.time() - started, 1)}
            log.write(json.dumps(row) + "\n")
            log.flush()
            print(json.dumps(row), flush=True)
    model.eval()
    model.fake_quant = True
    final = validate(model, data, held, args.result_weight, 4096)
    (out / "final.json").write_text(json.dumps(final, indent=2) + "\n", encoding="utf-8")
    torch.save(model.state_dict(), out / "model.pt")
    export.write_npz(model.quantize(), out / "weights.npz")
    print("quantized validation:", json.dumps(final))


if __name__ == "__main__":
    main()
