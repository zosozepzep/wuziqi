"""Stage 21 Route A end-to-end pipeline: purified ~6.2M corpus + Round-2 Multi-PV 5 distillation.

Resumable steps (skips already-completed artifacts automatically):
  1. Generate 165,000 strictly D4-disjoint balanced openings (excluding all 19 eval/source JSONs
     and all prior training opening/midstart txts). Split 125k mid-seeds + 40k balanced openings.
  2. Source A starts: harvest 60,000 high-tension mid-game / combat-divergence starts (ply 20..56)
     using promoted Stage 20 build-avx512-pgo (60% self-play + 40% cross-play vs Rapfi 4k).
  3. Audit A: assert 0 D4 leakage on starting files against all eval JSONs and prior txts.
  4. Source A Rapfi Multi-PV 5 (28k nodes, 16 procs) + pack stage21_mpv_mid.npz
     (--max-mate-tail 3, cross-dedup against all 8 historical .npz, eval D4 game guard).
  5. Source B Rapfi Multi-PV 5 (24k nodes, 16 procs) + pack stage21_mpv_bal.npz
     (--max-mate-tail 3, cross-dedup against all 8 historical .npz + stage21_mpv_mid.npz).
  6. Audit B: assert 0 D4 board-level leakage on all 2..8 stone positions in new .npz files,
     and print purified training pool phase & Multi-PV breakdown (gen0.npz retired from training).
  7. Train Mix192-P4-SP64 on RTX 5070 with anti-overfitting regularization (12+4 cosine +
     Dropout 0.08 + WD 0.0015 + EMA 0.9992 + QAT 0.05) -> training/weights/mix192-p4-stage21.npz.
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
    DATA / "early500k-openings.txt",
    DATA / "gen0-openings.txt",
    DATA / "gen1-openings.txt",
    DATA / "gen2-openings.txt",
    DATA / "hq1m-openings.txt",
    DATA / "stage18-openings.txt",
    DATA / "stage20-openings.txt",
    DATA / "stage20-midstarts.txt",
]
HIST_NPZS = [
    DATA / "early500k.npz",
    DATA / "gen0.npz",
    DATA / "gen1.npz",
    DATA / "gen2.npz",
    DATA / "hq1m.npz",
    DATA / "stage18_2m.npz",
    DATA / "stage20_mpv_mid.npz",
    DATA / "stage20_mpv_bal.npz",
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


def audit_starts_zero_leakage(txt_paths):
    sys.path.insert(0, str(ROOT))
    sys.path.insert(0, str(ROOT / "tools"))
    from generate_openings import family
    from training.openings import from_rapfi

    eval_fams, _ = _load_eval_families()
    prior_fams = set()
    for pt in PRIOR_TXTS:
        if pt.exists():
            for line in pt.read_text(encoding="ascii").splitlines():
                s = line.strip()
                if s:
                    prior_fams.add(family(from_rapfi(s.upper()), 15))

    total = 0
    eval_leaks = 0
    prior_dups = 0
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
    print(f"[AUDIT-A] Checked {total:,} Stage 21 starts against {len(eval_fams):,} eval D4 families "
          f"& {len(prior_fams):,} prior training D4 families -> eval_leaks={eval_leaks}, prior_dups={prior_dups}",
          flush=True)
    if eval_leaks > 0 or prior_dups > 0:
        raise RuntimeError(f"Start audit failed: eval_leaks={eval_leaks}, prior_dups={prior_dups}")


def audit_npz_zero_leakage(npz_paths):
    import numpy as np
    sys.path.insert(0, str(ROOT))
    sys.path.insert(0, str(ROOT / "tools"))
    from generate_openings import family

    eval_fams, max_len = _load_eval_families()
    checked = 0
    leaks = 0
    for npz in npz_paths:
        with np.load(npz) as d:
            boards = d["board"]
            mc = (boards != 0).sum(axis=(1, 2))
            idxs = np.where((mc >= 2) & (mc <= max_len))[0]
            for i in idxs:
                b = boards[i]
                blacks = list(zip(*np.where(b == 1)))
                whites = list(zip(*np.where(b == 2)))
                # family() only depends on (color, row, col) stone set via alternating indices
                moves = []
                for bi in range(max(len(blacks), len(whites))):
                    if bi < len(blacks):
                        moves.append((int(blacks[bi][0]), int(blacks[bi][1])))
                    if bi < len(whites):
                        moves.append((int(whites[bi][0]), int(whites[bi][1])))
                checked += 1
                if family(moves, 15) in eval_fams:
                    leaks += 1
    print(f"[AUDIT-B] Checked {checked:,} early boards (2..{max_len} stones) in Stage 21 .npz "
          f"against {len(eval_fams):,} eval D4 families -> leaks={leaks}", flush=True)
    if leaks > 0:
        raise RuntimeError(f"Board-level D4 leakage detected in packed .npz: {leaks}")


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
            print(f"[DATA] {Path(p).name:22} n={n:9,d} mpv={mpv:9,d} ({mpv/n*100:4.1f}%) | "
                  f"P0={c[0]/n*100:4.1f}% P1={c[1]/n*100:4.1f}% P2={c[2]/n*100:4.1f}% P3={c[3]/n*100:4.1f}%",
                  flush=True)
    print(f"[DATA] TOTAL                  n={all_n:9,d} mpv={all_mpv:9,d} ({all_mpv/all_n*100:4.1f}%) | "
          f"P0={tot[0]/all_n*100:4.1f}% P1={tot[1]/all_n*100:4.1f}% P2={tot[2]/all_n*100:4.1f}% P3={tot[3]/all_n*100:4.1f}%",
          flush=True)


def main():
    t_all = time.time()
    all_ops_txt = DATA / "stage21-openings.txt"
    mid_seed_txt = DATA / "stage21-mid-seeds.txt"
    bal_ops_txt = DATA / "stage21-bal-openings.txt"
    mid_starts_txt = DATA / "stage21-midstarts.txt"
    mid_dir = DATA / "stage21_mpv_mid"
    bal_dir = DATA / "stage21_mpv_bal"
    mid_npz = DATA / "stage21_mpv_mid.npz"
    bal_npz = DATA / "stage21_mpv_bal.npz"
    run_dir = ROOT / "training/runs/mix192-p4-stage21"
    out_weights = ROOT / "training/weights/mix192-p4-stage21.npz"

    # Step 1: 165,000 fresh strictly D4-disjoint balanced openings (125k mid-seeds + 40k bal)
    if not all_ops_txt.exists():
        cmd = [PY, "training/gen_hq_openings.py", "--count", "165000", "--seed", "202621",
               "--procs", "16", "--nodes", "4000", "--min-eval", "-140", "--max-eval", "100",
               "--white-ratio", "0.5", "--radius-mode", "early-balanced", "--out", str(all_ops_txt)]
        for ej in EVAL_JSONS:
            cmd += ["--exclude", str(ej)]
        for pt in PRIOR_TXTS:
            if pt.exists():
                cmd += ["--exclude-txt", str(pt)]
        run(cmd, "STEP1-OPENINGS-165K")

    lines = [l.strip() for l in all_ops_txt.read_text(encoding="ascii").splitlines() if l.strip()]
    if len(lines) < 165000:
        raise RuntimeError(f"Expected 165000 openings in {all_ops_txt}, got {len(lines)}")
    if not mid_seed_txt.exists():
        mid_seed_txt.write_text("\n".join(lines[:125000]) + "\n", encoding="ascii")
    if not bal_ops_txt.exists():
        bal_ops_txt.write_text("\n".join(lines[125000:165000]) + "\n", encoding="ascii")

    # Step 2: Source A high-tension mid-game + cross-play combat starts (60,000 target)
    if not mid_starts_txt.exists():
        cmd = [PY, "training/gen_midgame_starts.py",
               "--openings", str(mid_seed_txt), "--out", str(mid_starts_txt),
               "--engine", str(ROOT / "build-avx512-pgo/gomoku.exe"),
               "--count", "60000", "--procs", "16", "--nodes", "8000",
               "--min-ply", "20", "--max-ply", "56", "--max-abs-score", "8500",
               "--cross-rapfi-ratio", "0.40", "--rapfi-nodes", "4000", "--rapfi-max-abs-eval", "600",
               "--seed", "202621"]
        for ej in EVAL_JSONS:
            cmd += ["--exclude", str(ej)]
        for pt in PRIOR_TXTS:
            if pt.exists():
                cmd += ["--exclude-txt", str(pt)]
        cmd += ["--exclude-txt", str(bal_ops_txt)]
        run(cmd, "STEP2-MIDGAME-STARTS-60K")

    # Audit A: start-level zero leakage & zero overlap with prior training starts
    audit_starts_zero_leakage([bal_ops_txt, mid_starts_txt])

    # Step 3: Source A Rapfi Multi-PV 5 (28k nodes) + pack stage21_mpv_mid.npz
    if not mid_npz.exists():
        if not (mid_dir / "manifest.json").exists():
            if mid_dir.exists():
                shutil.rmtree(mid_dir)
            run([PY, "training/rapfi_selfplay.py",
                 "--openings", str(mid_starts_txt), "--out", str(mid_dir),
                 "--procs", "16", "--mean-nodes", "28000", "--min-nodes", "7000",
                 "--multipv", "5", "--no-multipv-after-mate", "--hashsize", "32"],
                "STEP3-RAPFI-MPV5-MID-60K")
        shards = sorted(mid_dir.glob("shard-*.txt"))
        pack_cmd = [PY, "-m", "training.dataset", *[str(s) for s in shards],
                    "--out", str(mid_npz), "--stats", str(DATA / "stage21_mpv_mid-stats.json"),
                    "--max-mate-tail", "3"]
        for hn in HIST_NPZS:
            if hn.exists():
                pack_cmd += ["--exclude-npz", str(hn)]
        for ej in EVAL_JSONS:
            pack_cmd += ["--exclude-eval-json", str(ej)]
        run(pack_cmd, "STEP3B-PACK-MID-NPZ")

    # Step 4: Source B Rapfi Multi-PV 5 (24k nodes) + pack stage21_mpv_bal.npz
    if not bal_npz.exists():
        if not (bal_dir / "manifest.json").exists():
            if bal_dir.exists():
                shutil.rmtree(bal_dir)
            run([PY, "training/rapfi_selfplay.py",
                 "--openings", str(bal_ops_txt), "--out", str(bal_dir),
                 "--procs", "16", "--mean-nodes", "24000", "--min-nodes", "6000",
                 "--multipv", "5", "--no-multipv-after-mate", "--hashsize", "32"],
                "STEP4-RAPFI-MPV5-BAL-40K")
        shards = sorted(bal_dir.glob("shard-*.txt"))
        pack_cmd = [PY, "-m", "training.dataset", *[str(s) for s in shards],
                    "--out", str(bal_npz), "--stats", str(DATA / "stage21_mpv_bal-stats.json"),
                    "--max-mate-tail", "3"]
        for hn in HIST_NPZS + [mid_npz]:
            if hn.exists():
                pack_cmd += ["--exclude-npz", str(hn)]
        for ej in EVAL_JSONS:
            pack_cmd += ["--exclude-eval-json", str(ej)]
        run(pack_cmd, "STEP4B-PACK-BAL-NPZ")

    # Audit B: board-level D4 zero leakage on packed .npz files
    audit_npz_zero_leakage([mid_npz, bal_npz])

    # Purified ~6.2M training pool (gen0.npz retired due to 71.3% B-win / 67.6% mate noise)
    train_npzs = [
        DATA / "hq1m.npz",
        DATA / "early500k.npz",
        DATA / "stage18_2m.npz",
        DATA / "stage20_mpv_mid.npz",
        DATA / "stage20_mpv_bal.npz",
        mid_npz,
        bal_npz,
    ]
    print_phase_stats(train_npzs)

    # Step 5: Train Mix192-P4-SP64 with anti-overfitting regularization on RTX 5070
    if not (run_dir / "weights.npz").exists():
        run([PY, "-m", "training.train",
             "--data", *[str(p) for p in train_npzs],
             "--out", str(run_dir),
             "--epochs", "16", "--quant-epochs", "4", "--batch", "2048",
             "--lr", "0.00105", "--weight-decay", "0.0015",
             "--result-weight", "0.5", "--value-weight", "2.5",
             "--hidden", "1024", "--dropout", "0.08", "--ema-decay", "0.9992",
             "--qat-lr-scale", "0.05",
             "--soft-policy-alpha", "0.85", "--soft-policy-temp", "120.0",
             "--late-weight", "1.25",
             "--d4-aug", "--amp", "--seed", "2021"],
            "STEP5-TRAIN-MIX192-STAGE21")

    shutil.copy2(run_dir / "weights.npz", out_weights)
    print(f"[DONE] Saved candidate weights to {out_weights}", flush=True)
    print(f"=== Stage 21 Route A Pipeline COMPLETE in {(time.time()-t_all)/60:.1f} min ===", flush=True)


if __name__ == "__main__":
    main()
