"""Stage 18 overnight automated pipeline:
1. Generate 50,000 strictly D4-disjoint balanced openings (3..6 ply).
2. Run 16-process AVX-512 VNNI Rapfi self-play (~2.1M-2.4M new samples) -> stage18_2m.npz.
3. Train mix128-p4-stage18 on merged ~4.4M samples (hq1m + gen0 + early500k + stage18_2m) on RTX 5070.
4. Build isolated candidate binary in build-stage18/, verify nn_parity (300/300 bit-exact),
   run 100-game self-play ablation vs Stage 16 (v08, 250ms 2t, --jobs 4),
   and run 100-game benchmark vs full-strength 4t+book Yixin 2017 (v08, 1000ms 4t, --jobs 2).
   Only promotes weights to src/ai/nn_weights.{h,c} if ablation passes (>= 53.0% win rate);
   otherwise restores Stage 16 weights safely while keeping all artifacts for inspection.
"""
import argparse
import json
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
VENV_PY = ROOT / "training" / ".venv" / "Scripts" / "python.exe"
SYS_PY = Path(sys.executable)

EXCLUDE_JSONS = [
    "data/openings/course-balanced-v07.json",
    "data/openings/course-balanced-v08.json",
    "data/openings/course-final-gate.json",
    "data/openings/dev.json",
    "data/openings/heldout.json",
    "data/openings/course-dev.json",
    "data/openings/course-dev-v06.json",
    "data/openings/yixin-dev-course.json",
    "data/openings/yixin-confirm-course-v053.json",
    "data/openings/course-confirm-v052.json",
    "data/openings/course-confirm-v053.json",
    "data/openings/course-confirm-v053b.json",
    "data/openings/course-confirm-v053c.json",
    "data/openings/course-gate-gen1.json",
    "data/openings/course-gate-gen2.json",
    "data/openings/renju-26.json",
]

EXCLUDE_TXTS = [
    "training/data/hq1m-openings.txt",
    "training/data/gen0-openings.txt",
    "training/data/gen1-openings.txt",
    "training/data/gen2-openings.txt",
    "training/data/early500k-openings.txt",
]


def log(msg, log_path):
    line = f"[{time.strftime('%Y-%m-%d %H:%M:%S')}] {msg}"
    print(line, flush=True)
    log_path.parent.mkdir(parents=True, exist_ok=True)
    with open(log_path, "a", encoding="utf-8") as f:
        f.write(line + "\n")


def run_step(cmd, desc, log_path, cwd=ROOT):
    log(f"START {desc}: {' '.join(map(str, cmd))}", log_path)
    t0 = time.time()
    proc = subprocess.Popen(
        [str(c) for c in cmd],
        cwd=str(cwd),
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding="utf-8",
        errors="replace",
        bufsize=1,
    )
    with open(log_path, "a", encoding="utf-8") as lf:
        for line in proc.stdout:
            sys.stdout.write(line)
            sys.stdout.flush()
            lf.write(line)
            lf.flush()
    rc = proc.wait()
    dt = time.time() - t0
    log(f"END {desc}: rc={rc} elapsed={dt:.1f}s ({dt/60:.1f}m)", log_path)
    if rc != 0:
        raise RuntimeError(f"Step failed ({desc}) with exit code {rc}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--openings-count", type=int, default=50000)
    parser.add_argument("--mean-nodes", type=int, default=12000)
    parser.add_argument("--procs", type=int, default=16)
    parser.add_argument("--epochs", type=int, default=40)
    parser.add_argument("--quant-epochs", type=int, default=6)
    parser.add_argument("--batch", type=int, default=1024)
    parser.add_argument("--lr", type=float, default=1.5e-3)
    parser.add_argument("--weight-decay", type=float, default=2e-4)
    parser.add_argument("--value-weight", type=float, default=2.5)
    parser.add_argument("--seed", type=int, default=18)
    parser.add_argument("--promote-threshold", type=float, default=0.53)
    args = parser.parse_args()

    py = VENV_PY if VENV_PY.exists() else SYS_PY
    log_path = ROOT / "training/runs/stage18-overnight.log"
    openings_txt = ROOT / "training/data/stage18-openings.txt"
    selfplay_dir = ROOT / "training/data/stage18_2m"
    npz_path = ROOT / "training/data/stage18_2m.npz"
    stats_path = ROOT / "training/data/stage18_2m-stats.json"
    run_dir = ROOT / "training/runs/mix128-p4-stage18"
    weights_npz = ROOT / "training/weights/mix128-p4-stage18.npz"

    log("=== Stage 18 Overnight Pipeline Starting ===", log_path)

    # Step 1: Generate balanced D4-disjoint openings
    if openings_txt.exists() and sum(1 for _ in open(openings_txt, encoding="ascii")) >= args.openings_count:
        log(f"SKIP Step 1: {openings_txt} already exists", log_path)
    else:
        cmd = [
            py, "training/gen_hq_openings.py",
            "--count", args.openings_count,
            "--seed", 202618,
            "--procs", args.procs,
            "--nodes", 2500,
            "--min-eval", -140,
            "--max-eval", 100,
            "--white-ratio", 0.44,
            "--lengths", "3,4,5,6",
            "--weights", "8,40,32,20",
            "--radius-mode", "early-balanced",
            "--out", openings_txt,
        ]
        for p in EXCLUDE_JSONS:
            if (ROOT / p).exists():
                cmd += ["--exclude", p]
        for p in EXCLUDE_TXTS:
            if (ROOT / p).exists():
                cmd += ["--exclude-txt", p]
        run_step(cmd, "Step 1: Generate 50k balanced openings", log_path)

    # Step 2: 16-process AVX-512 VNNI Rapfi self-play
    manifest = selfplay_dir / "manifest.json"
    if manifest.exists():
        log(f"SKIP Step 2a: {manifest} already exists", log_path)
    else:
        if selfplay_dir.exists():
            shutil.rmtree(selfplay_dir)
        cmd = [
            py, "training/rapfi_selfplay.py",
            "--openings", openings_txt,
            "--out", selfplay_dir,
            "--procs", args.procs,
            "--mean-nodes", args.mean_nodes,
            "--hashsize", 32,
        ]
        run_step(cmd, f"Step 2a: Rapfi self-play ({args.openings_count} games @ {args.mean_nodes} nodes)", log_path)

    if npz_path.exists():
        log(f"SKIP Step 2b: {npz_path} already exists", log_path)
    else:
        shards = sorted(selfplay_dir.glob("shard-*.txt"))
        if not shards:
            raise RuntimeError(f"No shard files found in {selfplay_dir}")
        cmd = [py, "-m", "training.dataset", *[str(s) for s in shards], "--out", npz_path, "--stats", stats_path]
        run_step(cmd, "Step 2b: Convert Rapfi shards to stage18_2m.npz", log_path)

    # Step 3: Train mix128-p4-stage18 on merged ~4.4M dataset
    if weights_npz.exists() and (run_dir / "final.json").exists():
        log(f"SKIP Step 3: {weights_npz} already exists", log_path)
    else:
        cmd = [
            py, "-m", "training.train",
            "--data",
            "training/data/hq1m.npz",
            "training/data/gen0.npz",
            "training/data/early500k.npz",
            str(npz_path),
            "--out", run_dir,
            "--epochs", args.epochs,
            "--quant-epochs", args.quant_epochs,
            "--batch", args.batch,
            "--lr", args.lr,
            "--weight-decay", args.weight_decay,
            "--result-weight", 0.5,
            "--value-weight", args.value_weight,
            "--hidden", 768,
            "--seed", args.seed,
            "--d4-aug",
            "--amp",
        ]
        run_step(cmd, "Step 3: Train mix128-p4-stage18 on ~4.4M samples", log_path)
        shutil.copy2(run_dir / "weights.npz", weights_npz)

    # Step 4: Isolated candidate export, build-stage18 compile, parity test, ablation & Yixin benchmark
    stage16_h = ROOT / "src/ai/nn_weights.h"
    stage16_c = ROOT / "src/ai/nn_weights.c"
    bak_h = run_dir / "nn_weights_stage16.h.bak"
    bak_c = run_dir / "nn_weights_stage16.c.bak"
    shutil.copy2(stage16_h, bak_h)
    shutil.copy2(stage16_c, bak_c)

    promoted = False
    try:
        run_step(
            [py, "-m", "training.export", "--from-npz", weights_npz, "--c", "src/ai/nn_weights"],
            "Step 4a: Export stage18 C weights temporarily for candidate build",
            log_path,
        )
        run_step(
            [
                "cmake", "-S", ".", "-B", "build-stage18", "-G", "Ninja",
                "-DCMAKE_BUILD_TYPE=Release",
                "-DGOMOKU_ENABLE_AVX512=ON",
                "-DGOMOKU_ENABLE_LTO=ON",
            ],
            "Step 4b: Configure build-stage18 (AVX-512 VNNI + LTO)",
            log_path,
        )
        run_step(
            ["cmake", "--build", "build-stage18", "--config", "Release"],
            "Step 4c: Build build-stage18 candidate binary",
            log_path,
        )
        # Immediately restore Stage 16 C weights so workspace stays clean during benchmarks
        shutil.copy2(bak_h, stage16_h)
        shutil.copy2(bak_c, stage16_c)

        # Bit-exact parity test on build-stage18/gomoku_nn_probe.exe vs stage18 weights
        run_step(
            [py, "tests/test_nn_parity.py", "build-stage18/gomoku_nn_probe.exe", str(weights_npz)],
            "Step 4d: Verify 300/300 bit-exact nn_parity on stage18",
            log_path,
        )

        # Step 4e: 100-game self-play ablation (Stage 18 vs Stage 16, v08, 250ms 2t, --jobs 4)
        ablation_cfg = ROOT / "experiments/configs/ablation-stage18-vs-stage16.json"
        ablation_out = ROOT / "experiments/results/ablation-stage18-vs-stage16"
        ablation_cfg.write_text(json.dumps({
            "root": "../..",
            "size": 15,
            "rules": "course2025",
            "seed": 18,
            "openings": "data/openings/course-balanced-v08.json",
            "pairs": 50,
            "depth": 32,
            "time_ms": 250,
            "nodes": 0,
            "hard_timeout_ms": 2000,
            "engines": {
                "a": {
                    "name": "stage18-4.4m-avx512-2t",
                    "command": ["build-stage18/gomoku.exe", "--eval", "nn", "--modern-search", "1", "--threads", "2", "--tt-mb", "64"],
                },
                "b": {
                    "name": "stage16-2.1m-avx512-2t",
                    "command": ["build-avx512/gomoku.exe", "--eval", "nn", "--modern-search", "1", "--threads", "2", "--tt-mb", "64"],
                },
            },
            "rules_options": {"center_first": True, "white_opening": "any"},
            "draw_white_wins": True,
        }, indent=2) + "\n", encoding="utf-8")

        if (ablation_out / "summary.json").exists():
            log(f"SKIP Step 4e: {ablation_out / 'summary.json'} already exists", log_path)
        else:
            if ablation_out.exists():
                shutil.rmtree(ablation_out)
            run_step(
                [py, "tools/arena.py", "--config", ablation_cfg, "--output", ablation_out, "--jobs", "4"],
                "Step 4e: 100-game self-play ablation (Stage 18 vs Stage 16)",
                log_path,
            )

        ab_summary = json.loads((ablation_out / "summary.json").read_text(encoding="utf-8"))
        a_rate = ab_summary.get("a_score_rate") or 0.0
        log(f"Ablation result: a_win={ab_summary['a_win']} b_win={ab_summary['b_win']} score_rate={a_rate:.4f}", log_path)

        # Step 4f: 100-game benchmark vs full-strength 4t+book Yixin 2017 on course-balanced-v08
        yixin_cfg = ROOT / "experiments/configs/yixin-max-balanced-v08-stage18.json"
        yixin_out = ROOT / "experiments/results/yixin-max-balanced-v08-stage18"
        yixin_cfg.write_text(json.dumps({
            "root": "../..",
            "size": 15,
            "rules": "course2025",
            "seed": 8,
            "openings": "data/openings/course-balanced-v08.json",
            "pairs": 50,
            "depth": 32,
            "time_ms": 1000,
            "nodes": 0,
            "hard_timeout_ms": 2500,
            "engines": {
                "a": {
                    "name": "stage18-4.4m-avx512-4t",
                    "command": ["build-stage18/gomoku.exe", "--eval", "nn", "--modern-search", "1", "--threads", "4", "--tt-mb", "64"],
                },
                "b": {
                    "name": "Yixin2017-4t-book",
                    "protocol": "yixin",
                    "command": ["enemy/yixin2017/app/engine.exe"],
                    "cwd": "enemy/yixin2017/app",
                    "assets": ["config.c", "base.dat"],
                    "options": {"thread_num": 4, "hash_size": 524288, "usedatabase": 1},
                },
            },
            "rules_options": {"center_first": True, "white_opening": "any"},
            "draw_white_wins": True,
        }, indent=2) + "\n", encoding="utf-8")

        if (yixin_out / "summary.json").exists():
            log(f"SKIP Step 4f: {yixin_out / 'summary.json'} already exists", log_path)
        else:
            if yixin_out.exists():
                shutil.rmtree(yixin_out)
            run_step(
                [py, "tools/arena.py", "--config", yixin_cfg, "--output", yixin_out, "--jobs", "2"],
                "Step 4f: 100-game benchmark vs full-strength 4t+book Yixin 2017 (v08)",
                log_path,
            )

        yx_summary = json.loads((yixin_out / "summary.json").read_text(encoding="utf-8"))
        log(f"Yixin 4t+book v08 result: a_win={yx_summary['a_win']} b_win={yx_summary['b_win']} "
            f"score_rate={yx_summary['a_score_rate']:.4f} terms={yx_summary['termination_counts']}", log_path)

        # Promote weights only if ablation meets threshold
        if a_rate >= args.promote_threshold:
            log(f"PROMOTING Stage 18 weights (ablation {a_rate:.4f} >= {args.promote_threshold:.2f})...", log_path)
            run_step(
                [py, "-m", "training.export", "--from-npz", weights_npz, "--c", "src/ai/nn_weights"],
                "Promote: Export stage18 C weights to src/ai/nn_weights",
                log_path,
            )
            cm = ROOT / "CMakeLists.txt"
            cm_txt = cm.read_text(encoding="utf-8")
            cm_new = cm_txt.replace("mix128-p4-stage16.npz", "mix128-p4-stage18.npz")
            if cm_new != cm_txt:
                cm.write_text(cm_new, encoding="utf-8")
            run_step(["cmake", "--build", "build", "--config", "Release"], "Promote: Rebuild AVX2 build/", log_path)
            run_step(["cmake", "--build", "build-avx512", "--config", "Release"], "Promote: Rebuild AVX-512 build-avx512/", log_path)
            run_step(["ctest", "--test-dir", "build", "--output-on-failure", "-C", "Release"], "Promote: ctest build/", log_path)
            run_step(["ctest", "--test-dir", "build-avx512", "--output-on-failure", "-C", "Release"], "Promote: ctest build-avx512/", log_path)
            promoted = True
        else:
            log(f"NOT PROMOTED: ablation {a_rate:.4f} < {args.promote_threshold:.2f}; Stage 16 remains active in src/ai/nn_weights.", log_path)
    except Exception:
        # Guarantee Stage 16 C weights are never left half-mutated on error
        if not promoted and bak_h.exists() and bak_c.exists():
            shutil.copy2(bak_h, stage16_h)
            shutil.copy2(bak_c, stage16_c)
        raise

    log(f"=== Stage 18 Overnight Pipeline Completed (promoted={promoted}) ===", log_path)


if __name__ == "__main__":
    main()
