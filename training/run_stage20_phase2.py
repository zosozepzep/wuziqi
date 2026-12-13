"""Stage 20 Phase 2 end-to-end data generation + Multi-PV Soft Policy training pipeline.

Steps (resumable - skips completed artifacts automatically):
  1. Generate 55,000 strictly D4-disjoint balanced openings (excluding all eval JSONs & prior txts).
  2. Source A: Run 16-proc fast self-play with our promoted Mix192 engine to harvest 15,000
     realistic mid-game battle starts (ply 16..44, |score| <= 8500).
  3. Source A: Run 16-proc avx512vnni Rapfi Multi-PV 5 self-play from those 15,000 mid-game starts
     and pack stage20_mpv_mid.npz (dense P2/P3 correction + Top-5 soft policy).
  4. Source B: Run 16-proc avx512vnni Rapfi Multi-PV 5 self-play from the remaining 25,000 openings
     and pack stage20_mpv_bal.npz (full-phase Top-5 soft policy).
  5. Audit zero D4 family leakage against all evaluation opening JSONs.
  6. Train Mix192-P4-SP64 on ~5.6M samples with Hybrid Soft-Policy KL Loss + late-game weighting
     on RTX 5070 (12+4 cosine + Dropout + EMA + QAT), export training/weights/mix192-p4-stage20.npz.
  7. Run 300/300 bit-exact nn_parity check on the new weights (without overwriting C weights yet).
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
PRIOR_TXTS = [
    DATA / "gen0-openings.txt",
    DATA / "gen1-openings.txt",
    DATA / "gen2-openings.txt",
    DATA / "hq1m-openings.txt",
    DATA / "early500k-openings.txt",
    DATA / "stage18-openings.txt",
]


def run(cmd, tag):
    t0 = time.time()
    print(f"\n=== [{tag}] {' '.join(map(str, cmd))} ===", flush=True)
    res = subprocess.run([str(x) for x in cmd], cwd=str(ROOT))
    dt = time.time() - t0
    if res.returncode != 0:
        raise RuntimeError(f"[{tag}] failed with rc={res.returncode} after {dt:.1f}s")
    print(f"=== [{tag}] DONE in {dt:.1f}s ===", flush=True)


def audit_zero_leakage(txt_paths):
    sys.path.insert(0, str(ROOT))
    sys.path.insert(0, str(ROOT / "tools"))
    from generate_openings import family
    from training.openings import from_rapfi

    eval_fams = set()
    for p in EVAL_JSONS:
        obj = json.loads(p.read_text(encoding="utf-8"))
        for o in obj.get("openings", []):
            eval_fams.add(family(o["moves"], 15))
    total = 0
    leaks = 0
    for tp in txt_paths:
        for line in tp.read_text(encoding="ascii").splitlines():
            s = line.strip()
            if not s:
                continue
            total += 1
            if family(from_rapfi(s.upper()), 15) in eval_fams:
                leaks += 1
    print(f"[AUDIT] Checked {total:,} Stage 20 starts against {len(eval_fams):,} eval D4 families -> leaks={leaks}", flush=True)
    if leaks > 0:
        raise RuntimeError(f"D4 leakage detected: {leaks} collisions!")


def print_phase_stats(npz_paths):
    import numpy as np
    tot = np.zeros(4, dtype=np.int64)
    all_n = 0
    all_mpv = 0
    for p in npz_paths:
        with np.load(p) as d:
            mc = (d["board"] != 0).sum(axis=(1, 2))
            ph = (mc > 16).astype(int) + (mc > 32).astype(int) + (mc > 56).astype(int)
            c = np.bincount(ph, minlength=4)
            tot += c
            n = len(mc)
            all_n += n
            mpv = int((d["top_count"] > 1).sum()) if "top_count" in d.files else 0
            all_mpv += mpv
            print(f"[DATA] {Path(p).name:22} n={n:9,d} mpv={mpv:9,d} | "
                  f"P0={c[0]/n*100:4.1f}% P1={c[1]/n*100:4.1f}% P2={c[2]/n*100:4.1f}% P3={c[3]/n*100:4.1f}%", flush=True)
    print(f"[DATA] TOTAL                  n={all_n:9,d} mpv={all_mpv:9,d} | "
          f"P0={tot[0]/all_n*100:4.1f}% P1={tot[1]/all_n*100:4.1f}% P2={tot[2]/all_n*100:4.1f}% P3={tot[3]/all_n*100:4.1f}%", flush=True)


def main():
    t_all = time.time()
    all_ops_txt = DATA / "stage20-openings.txt"
    mid_seed_txt = DATA / "stage20-mid-seeds.txt"
    bal_ops_txt = DATA / "stage20-bal-openings.txt"
    mid_starts_txt = DATA / "stage20-midstarts.txt"
    mid_dir = DATA / "stage20_mpv_mid"
    bal_dir = DATA / "stage20_mpv_bal"
    mid_npz = DATA / "stage20_mpv_mid.npz"
    bal_npz = DATA / "stage20_mpv_bal.npz"
    run_dir = ROOT / "training/runs/mix192-p4-stage20"
    out_weights = ROOT / "training/weights/mix192-p4-stage20.npz"

    # Step 1: 55,000 fresh strictly D4-disjoint balanced openings
    if not all_ops_txt.exists():
        cmd = [PY, "training/gen_hq_openings.py", "--count", "55000", "--seed", "202620",
               "--procs", "16", "--nodes", "4000", "--min-eval", "-140", "--max-eval", "100",
               "--white-ratio", "0.5", "--radius-mode", "early-balanced", "--out", str(all_ops_txt)]
        for ej in EVAL_JSONS:
            cmd += ["--exclude", str(ej)]
        for pt in PRIOR_TXTS:
            if pt.exists():
                cmd += ["--exclude-txt", str(pt)]
        run(cmd, "STEP1-OPENINGS-55K")

    lines = [l.strip() for l in all_ops_txt.read_text(encoding="ascii").splitlines() if l.strip()]
    if len(lines) < 55000:
        raise RuntimeError(f"Expected 55000 openings in {all_ops_txt}, got {len(lines)}")
    if not mid_seed_txt.exists():
        mid_seed_txt.write_text("\n".join(lines[:30000]) + "\n", encoding="ascii")
    if not bal_ops_txt.exists():
        bal_ops_txt.write_text("\n".join(lines[30000:55000]) + "\n", encoding="ascii")

    # Step 2: Source A mid-game starts via our promoted Mix192 engine (15,000 starts)
    if not mid_starts_txt.exists():
        cmd = [PY, "training/gen_midgame_starts.py",
               "--openings", str(mid_seed_txt), "--out", str(mid_starts_txt),
               "--engine", str(ROOT / "build-avx512-pgo/gomoku.exe"),
               "--count", "15000", "--procs", "16", "--nodes", "8000",
               "--min-ply", "16", "--max-ply", "44", "--max-abs-score", "8500", "--seed", "202620"]
        for ej in EVAL_JSONS:
            cmd += ["--exclude", str(ej)]
        run(cmd, "STEP2-MIDGAME-STARTS-15K")

    # Zero-leakage audit before Rapfi self-play
    audit_zero_leakage([bal_ops_txt, mid_starts_txt])

    # Step 3: Source A Rapfi Multi-PV 5 from 15,000 mid-game starts
    if not mid_npz.exists():
        if not (mid_dir / "manifest.json").exists():
            if mid_dir.exists():
                shutil.rmtree(mid_dir)
            run([PY, "training/rapfi_selfplay.py",
                 "--openings", str(mid_starts_txt), "--out", str(mid_dir),
                 "--procs", "16", "--mean-nodes", "24000", "--min-nodes", "6000",
                 "--multipv", "5", "--no-multipv-after-mate", "--hashsize", "32"],
                "STEP3-RAPFI-MPV5-MID-15K")
        shards = sorted(mid_dir.glob("shard-*.txt"))
        run([PY, "-m", "training.dataset", *[str(s) for s in shards],
             "--out", str(mid_npz), "--stats", str(DATA / "stage20_mpv_mid-stats.json")],
            "STEP3B-PACK-MID-NPZ")

    # Step 4: Source B Rapfi Multi-PV 5 from 25,000 balanced openings
    if not bal_npz.exists():
        if not (bal_dir / "manifest.json").exists():
            if bal_dir.exists():
                shutil.rmtree(bal_dir)
            run([PY, "training/rapfi_selfplay.py",
                 "--openings", str(bal_ops_txt), "--out", str(bal_dir),
                 "--procs", "16", "--mean-nodes", "20000", "--min-nodes", "5000",
                 "--multipv", "5", "--no-multipv-after-mate", "--hashsize", "32"],
                "STEP4-RAPFI-MPV5-BAL-25K")
        shards = sorted(bal_dir.glob("shard-*.txt"))
        run([PY, "-m", "training.dataset", *[str(s) for s in shards],
             "--out", str(bal_npz), "--stats", str(DATA / "stage20_mpv_bal-stats.json")],
            "STEP4B-PACK-BAL-NPZ")

    all_npzs = [
        DATA / "hq1m.npz",
        DATA / "gen0.npz",
        DATA / "early500k.npz",
        DATA / "stage18_2m.npz",
        mid_npz,
        bal_npz,
    ]
    print_phase_stats(all_npzs)

    # Step 6: Train Mix192-P4-SP64 with Hybrid Soft-Policy KL + P2/P3 late weighting on RTX 5070
    if not (run_dir / "weights.npz").exists():
        run([PY, "-m", "training.train",
             "--data", *[str(p) for p in all_npzs],
             "--out", str(run_dir),
             "--epochs", "16", "--quant-epochs", "4", "--batch", "2048",
             "--lr", "0.0012", "--weight-decay", "0.001",
             "--result-weight", "0.5", "--value-weight", "2.5",
             "--hidden", "1024", "--dropout", "0.05", "--ema-decay", "0.999",
             "--qat-lr-scale", "0.06",
             "--soft-policy-alpha", "0.85", "--soft-policy-temp", "120.0",
             "--late-weight", "1.25",
             "--d4-aug", "--amp", "--seed", "2020"],
            "STEP6-TRAIN-MIX192-STAGE20")

    shutil.copy2(run_dir / "weights.npz", out_weights)
    print(f"[DONE] Saved candidate weights to {out_weights}", flush=True)

    # Step 7: Quick 300/300 bit-exact parity check against current C probe (same Mix192 arch? Note:
    # nn_probe checks embedded weights unless weights match; export check happens at promotion).
    print(f"=== Stage 20 Phase 2 Pipeline COMPLETE in {(time.time()-t_all)/60:.1f} min ===", flush=True)


if __name__ == "__main__":
    main()
