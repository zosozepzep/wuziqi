"""Stage 22.3 end-to-end pure-strength pipeline (fast seed reuse + strict 0-leakage):
  1. Reuse unused strictly 0-leakage balanced opening seeds from stage21-mid-seeds.txt
     (filtering out any opening prefix already used in stage21-midstarts.txt) -> ~65k unused seeds.
  2. Harvest 35,000 high-tension P1/P2 combat starts (ply 12..44, targeting the exact MPV
     trough in P1 13-22 and P2 23-34) using Stage 22.2B build-avx512-pgo (60% self-play +
     40% cross-play vs Rapfi 4k).
  3. Audit A: assert 0 D4 leakage on starts against all eval JSONs and all prior midstarts.
  4. Run 16-proc avx512vnni Rapfi Multi-PV 5 at deeper 36k mean nodes -> pack full-tail
     stage22_mpv_p1p2.npz (strict cross-dedup against all prior .npz + eval D4 guard).
  5. Audit B: assert 0 D4 board-level leakage on all 2..8 stone positions.
  6. Train zero-overhead Mix192-P6-Pol4 (6-Phase Value + 4-Phase Spatial Policy) on RTX 5070
     over the strict superset of v3 (keeping gen0.npz + full tails) + stage22_mpv_p1p2.npz,
     with result_weight=0.35 to curb late-game optimism bias.
"""
import json
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PY = str(ROOT / "training/.venv/Scripts/python.exe")
DATA = ROOT / "training/data"
OPENINGS_DIR = ROOT / "data/openings"

EVAL_JSONS = sorted(OPENINGS_DIR.glob("*.json"))
PRIOR_MIDSTART_TXTS = [
    DATA / "stage20-midstarts.txt",
    DATA / "stage21-midstarts.txt",
]
CORE_V3_NPZS = [
    DATA / "hq1m.npz",
    DATA / "gen0.npz",
    DATA / "early500k.npz",
    DATA / "stage18_2m.npz",
    DATA / "stage20_mpv_mid.npz",
    DATA / "stage20_mpv_bal.npz",
    DATA / "stage21_mpv_mid.npz",
    DATA / "stage21_mpv_bal_full.npz",
]
DEDUP_NPZS = CORE_V3_NPZS + [
    DATA / "gen1.npz",
    DATA / "gen2.npz",
]


def run(cmd, tag):
    t0 = time.time()
    print(f"\n=== [{tag}] {time.strftime('%Y-%m-%d %H:%M:%S')} | {' '.join(map(str, cmd))} ===", flush=True)
    res = subprocess.run([str(x) for x in cmd], cwd=str(ROOT))
    dt = time.time() - t0
    if res.returncode != 0:
        raise RuntimeError(f"[{tag}] failed with rc={res.returncode} after {dt:.1f}s")
    print(f"=== [{tag}] DONE in {dt:.1f}s ({dt/60:.1f}m) ===", flush=True)


def _load_eval_families():
    sys.path.insert(0, str(ROOT))
    sys.path.insert(0, str(ROOT / "tools"))
    from generate_openings import family

    eval_fams = set()
    max_len = 0
    for p in EVAL_JSONS:
        obj = json.loads(p.read_text(encoding="utf-8"))
        for o in obj.get("openings", []):
            moves = o["moves"]
            if len(moves) >= 2:
                eval_fams.add(family(moves, 15))
                if len(moves) > max_len:
                    max_len = len(moves)
    return eval_fams, max_len


def build_unused_seeds(out_txt):
    """Extract unused balanced seeds from stage21-mid-seeds.txt whose prefix was never used in stage21-midstarts.txt."""
    sys.path.insert(0, str(ROOT))
    sys.path.insert(0, str(ROOT / "tools"))
    from generate_openings import family
    from training.openings import from_rapfi

    eval_fams, _ = _load_eval_families()
    used_prefixes = set()
    mid21 = DATA / "stage21-midstarts.txt"
    if mid21.exists():
        for line in mid21.read_text(encoding="ascii").splitlines():
            s = line.strip().upper()
            if not s:
                continue
            mvs = from_rapfi(s)
            for k in (3, 4, 5, 6):
                if len(mvs) >= k:
                    used_prefixes.add(family(mvs[:k], 15))

    seeds_src = DATA / "stage21-mid-seeds.txt"
    unused = []
    skipped_used = skipped_eval = 0
    for line in seeds_src.read_text(encoding="ascii").splitlines():
        s = line.strip()
        if not s:
            continue
        mvs = from_rapfi(s.upper())
        fam = family(mvs, 15)
        if fam in eval_fams:
            skipped_eval += 1
            continue
        if fam in used_prefixes:
            skipped_used += 1
            continue
        unused.append(s)
    out_txt.write_text("\n".join(unused) + "\n", encoding="ascii")
    print(f"[STEP1-SEEDS] Extracted {len(unused):,} unused 0-leakage seeds "
          f"(skipped_used={skipped_used:,}, skipped_eval={skipped_eval})", flush=True)
    if len(unused) < 40000:
        raise RuntimeError(f"Expected >= 40000 unused seeds, got {len(unused)}")


def audit_starts_zero_leakage(txt_paths):
    sys.path.insert(0, str(ROOT))
    sys.path.insert(0, str(ROOT / "tools"))
    from generate_openings import family
    from training.openings import from_rapfi

    eval_fams, _ = _load_eval_families()
    prior_fams = set()
    for pt in PRIOR_MIDSTART_TXTS:
        if pt.exists():
            for line in pt.read_text(encoding="ascii").splitlines():
                s = line.strip()
                if s:
                    prior_fams.add(family(from_rapfi(s.upper()), 15))

    total = eval_leaks = prior_dups = 0
    for tp in txt_paths:
        for line in tp.read_text(encoding="ascii").splitlines():
            s = line.strip()
            if not s:
                continue
            total += 1
            fam = family(from_rapfi(s.upper()), 15)
            if fam in eval_fams:
                eval_leaks += 1
            if fam in prior_fams:
                prior_dups += 1
    print(f"[AUDIT-A] Checked {total:,} Stage 22 starts against {len(eval_fams):,} eval D4 families "
          f"& {len(prior_fams):,} prior midstart D4 families -> eval_leaks={eval_leaks}, prior_dups={prior_dups}",
          flush=True)
    if eval_leaks > 0 or prior_dups > 0:
        raise RuntimeError(f"Start audit failed: eval_leaks={eval_leaks}, prior_dups={prior_dups}")


def audit_npz_zero_leakage(npz_paths):
    import numpy as np
    sys.path.insert(0, str(ROOT))
    sys.path.insert(0, str(ROOT / "tools"))
    from generate_openings import family

    eval_fams, max_len = _load_eval_families()
    checked = leaks = 0
    for npz in npz_paths:
        with np.load(npz) as d:
            boards = d["board"]
            mc = (boards != 0).sum(axis=(1, 2))
            idx = np.nonzero((mc >= 2) & (mc <= max_len))[0]
            checked += len(idx)
            for i in idx:
                b = boards[i]
                blacks = list(zip(*np.nonzero(b == 1)))
                whites = list(zip(*np.nonzero(b == 2)))
                if len(blacks) == len(whites) or len(blacks) == len(whites) + 1:
                    moves = []
                    for j in range(len(blacks) + len(whites)):
                        moves.append(blacks[j // 2] if j % 2 == 0 else whites[j // 2])
                    if family(moves, 15) in eval_fams:
                        leaks += 1
    print(f"[AUDIT-B] Checked {checked:,} early boards (2..{max_len} stones) -> eval_leaks={leaks}", flush=True)
    if leaks > 0:
        raise RuntimeError(f"Board-level eval leakage detected: {leaks}")


def print_phase_stats(npz_paths):
    import numpy as np
    bins = [(0, 12, "P0"), (13, 22, "P1"), (23, 34, "P2"), (35, 48, "P3"), (49, 68, "P4"), (69, 225, "P5")]
    tot = np.zeros(6, dtype=np.int64)
    tot_mpv = np.zeros(6, dtype=np.int64)
    all_n = all_mpv = 0
    for p in npz_paths:
        with np.load(p) as d:
            mc = (d["board"] != 0).sum(axis=(1, 2))
            mpv_mask = (d["top_count"] > 1) if "top_count" in d.files else np.zeros(len(mc), dtype=bool)
            n = len(mc)
            m = int(mpv_mask.sum())
            all_n += n
            all_mpv += m
            for bi, (lo, hi, _) in enumerate(bins):
                mask = (mc >= lo) & (mc <= hi)
                tot[bi] += int(mask.sum())
                tot_mpv[bi] += int((mask & mpv_mask).sum())
            print(f"[DATA] {Path(p).name:26s} n={n:9,d} mpv={m:8,d} ({m/n*100:4.1f}%)", flush=True)
    print(f"[DATA] TOTAL                      n={all_n:9,d} mpv={all_mpv:8,d} ({all_mpv/all_n*100:4.1f}%)", flush=True)
    for bi, (lo, hi, name) in enumerate(bins):
        print(f"       {name} ({lo:2d}..{hi:3d}): n={tot[bi]:9,d} ({tot[bi]/all_n*100:4.1f}%) | "
              f"mpv={tot_mpv[bi]:7,d} ({tot_mpv[bi]/max(1,tot[bi])*100:4.1f}%)", flush=True)


def main():
    t_all = time.time()
    seed_ops_txt = DATA / "stage22-seed-openings.txt"
    p1p2_starts_txt = DATA / "stage22-p1p2-starts.txt"
    p1p2_dir = DATA / "stage22_mpv_p1p2"
    p1p2_npz = DATA / "stage22_mpv_p1p2.npz"
    run_dir = ROOT / "training/runs/mix192-p6-pol4-stage22"
    out_weights = ROOT / "training/weights/mix192-p6-pol4-stage22.npz"

    # Step 1: Extract ~65k unused strictly 0-leakage seeds (instant!)
    if not seed_ops_txt.exists():
        build_unused_seeds(seed_ops_txt)

    # Step 2: Harvest 35,000 high-tension P1/P2 combat starts (ply 12..44) with Stage 22.2B engine
    if not p1p2_starts_txt.exists():
        cmd = [PY, "training/gen_midgame_starts.py",
               "--openings", str(seed_ops_txt), "--out", str(p1p2_starts_txt),
               "--engine", str(ROOT / "build-avx512-pgo/gomoku.exe"),
               "--count", "35000", "--procs", "16", "--nodes", "8000",
               "--min-ply", "12", "--max-ply", "44", "--max-abs-score", "8500",
               "--cross-rapfi-ratio", "0.40", "--rapfi-nodes", "4000", "--rapfi-max-abs-eval", "550",
               "--seed", "202622"]
        for ej in EVAL_JSONS:
            cmd += ["--exclude", str(ej)]
        for pt in PRIOR_MIDSTART_TXTS:
            if pt.exists():
                cmd += ["--exclude-txt", str(pt)]
        run(cmd, "STEP2-P1P2-STARTS-35K")

    # Audit A: start-level zero leakage
    audit_starts_zero_leakage([p1p2_starts_txt])

    # Step 3: Deeper Rapfi@36k Multi-PV 5 selfplay + full-tail packing (NO --max-mate-tail!)
    if not p1p2_npz.exists():
        if not (p1p2_dir / "manifest.json").exists():
            if p1p2_dir.exists():
                shutil.rmtree(p1p2_dir)
            run([PY, "training/rapfi_selfplay.py",
                 "--openings", str(p1p2_starts_txt), "--out", str(p1p2_dir),
                 "--procs", "16", "--mean-nodes", "36000", "--min-nodes", "9000",
                 "--multipv", "5", "--no-multipv-after-mate", "--hashsize", "32"],
                "STEP3-RAPFI-MPV5-36K-35K")
        shards = sorted(p1p2_dir.glob("shard-*.txt"))
        pack_cmd = [PY, "-m", "training.dataset", *[str(s) for s in shards],
                    "--out", str(p1p2_npz), "--stats", str(DATA / "stage22_mpv_p1p2-stats.json")]
        for hn in DEDUP_NPZS:
            if hn.exists():
                pack_cmd += ["--exclude-npz", str(hn)]
        for ej in EVAL_JSONS:
            pack_cmd += ["--exclude-eval-json", str(ej)]
        run(pack_cmd, "STEP3B-PACK-P1P2-NPZ")

    # Audit B: board-level zero leakage
    audit_npz_zero_leakage([p1p2_npz])

    # Strict superset of Stage 21 v3 (keeps gen0.npz + full tails!) + Stage 22 P1/P2 36k MPV5
    train_npzs = CORE_V3_NPZS + [p1p2_npz]
    print_phase_stats(train_npzs)

    # Step 4: Train Mix192-P6-Pol4 on RTX 5070
    if not (run_dir / "weights.npz").exists():
        run([PY, "-m", "training.train",
             "--data", *[str(p) for p in train_npzs],
             "--out", str(run_dir),
             "--val-phases", "6", "--pol-phases", "4",
             "--epochs", "16", "--quant-epochs", "4", "--batch", "2048",
             "--lr", "0.0012", "--weight-decay", "0.001",
             "--result-weight", "0.35", "--value-weight", "2.5",
             "--hidden", "1024", "--dropout", "0.05", "--ema-decay", "0.999",
             "--qat-lr-scale", "0.06",
             "--soft-policy-alpha", "0.85", "--soft-policy-temp", "110.0",
             "--late-weight", "1.20",
             "--d4-aug", "--amp", "--seed", "20221"],
            "STEP4-TRAIN-MIX192-P6-POL4-STAGE22")

    shutil.copy2(run_dir / "weights.npz", out_weights)
    print(f"[DONE] Saved candidate weights to {out_weights}", flush=True)
    print(f"=== Stage 22.3 Pipeline COMPLETE in {(time.time()-t_all)/60:.1f} min ===", flush=True)


if __name__ == "__main__":
    main()
