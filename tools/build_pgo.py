"""Two-stage Profile-Guided Optimization (PGO) build helper for GCC/Ninja.

Optional local automation wrapper around standard CMake PGO steps.
Uses standard public Renju-26 openings (strictly isolated from evaluation suites)
and plays multi-move self-play games so GCC captures tens of millions of real
Alpha-Beta, NN, TT, VCT, and VCF branch samples.

Usage:
  python tools/build_pgo.py --build-dir build-avx512-pgo --avx512 ON
"""
import argparse
import json
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
from engine_process import Engine  # noqa: E402


def load_sample_openings(limit=6):
    data = json.loads((ROOT / "data/openings/renju-26.json").read_text(encoding="utf-8"))
    ops = [o["moves"] for o in data["openings"]]
    if limit <= 0 or limit >= len(ops):
        return ops
    step = max(1, len(ops) // limit)
    return ops[::step][:limit]


def run(cmd):
    print(">>>", " ".join(map(str, cmd)), flush=True)
    res = subprocess.run([str(x) for x in cmd], cwd=str(ROOT))
    if res.returncode != 0:
        raise RuntimeError(f"Command failed (rc={res.returncode}): {cmd}")


def run_profile_workload(exe_path, openings, plies_per_game=10, time_ms=400, threads=4):
    total_nodes = 0
    total_ms = 0
    search_moves = 0
    depths = []
    for moves in openings:
        cmd = [str(exe_path), "--mode", "protocol", "--size", "15", "--rules", "course2025",
               "--eval", "nn", "--modern-search", "1", "--threads", str(threads),
               "--tt-mb", "64", "--time-ms", str(time_ms), "--depth", "32", "--nodes", "0"]
        eng = Engine(cmd, str(ROOT), timeout_ms=time_ms + 3000)
        try:
            eng.detect()
            for r, c in moves:
                eng.request(f"play {r + 1} {c + 1}")
            for _ in range(plies_per_game):
                resp, _ = eng.request("genmove")
                st = eng.stats()
                if st.get("nodes", 0) >= 10000 and st.get("elapsed_ms", 0) >= 50:
                    total_nodes += st["nodes"]
                    total_ms += st["elapsed_ms"]
                    search_moves += 1
                    if st.get("depth"):
                        depths.append(st["depth"])
                if not resp.startswith("MOVE ") or not resp.endswith(" ongoing"):
                    break
        finally:
            eng.close()
    nps = total_nodes / max(1e-3, total_ms / 1000.0) / 1000.0
    avg_d = sum(depths) / max(1, len(depths))
    return total_nodes, total_ms, nps, search_moves, avg_d


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", default="build-avx512-pgo")
    parser.add_argument("--avx512", choices=("ON", "OFF"), default="ON")
    parser.add_argument("--avxvnni", choices=("ON", "OFF"), default="OFF")
    parser.add_argument("--profile-openings", type=int, default=6)
    parser.add_argument("--profile-plies", type=int, default=12)
    parser.add_argument("--profile-ms", type=int, default=350)
    parser.add_argument("--threads", type=int, default=4)
    parser.add_argument("--bench-baseline", default="build-avx512/gomoku.exe")
    args = parser.parse_args()

    bdir = ROOT / args.build_dir
    pgo_dir = bdir / "pgo"
    if pgo_dir.exists():
        shutil.rmtree(pgo_dir)

    t0 = time.time()
    # Stage 1: Build instrumented binary (-fprofile-generate)
    run(["cmake", "-S", ".", "-B", bdir, "-G", "Ninja",
         "-DCMAKE_BUILD_TYPE=Release",
         f"-DGOMOKU_ENABLE_AVX512={args.avx512}",
         f"-DGOMOKU_ENABLE_AVXVNNI={args.avxvnni}",
         "-DGOMOKU_ENABLE_LTO=ON",
         "-DGOMOKU_PGO=GENERATE"])
    run(["cmake", "--build", bdir, "--config", "Release", "--target", "gomoku", "gomoku_nn_tests"])

    # Stage 2: Collect rich real-search & NN profiles
    openings = load_sample_openings(args.profile_openings)
    print(f"[PGO] Collecting profile across {len(openings)} real openings x {args.profile_plies} plies...", flush=True)
    n1, m1, nps1, sm1, d1 = run_profile_workload(
        bdir / "gomoku.exe", openings, plies_per_game=args.profile_plies,
        time_ms=args.profile_ms, threads=args.threads)
    run([bdir / "gomoku_nn_tests.exe"])
    gcda_count = len(list(pgo_dir.rglob("*.gcda")))
    print(f"[PGO] Collected {gcda_count} .gcda files: {sm1} search moves, {n1:,} nodes, instrumented NPS={nps1:.1f}k, avg_depth={d1:.2f}", flush=True)
    if gcda_count == 0 or n1 < 1000000:
        raise RuntimeError(f"Insufficient PGO profile data: gcda={gcda_count}, nodes={n1}")

    # Stage 3: Rebuild with -fprofile-use + LTO
    run(["cmake", "-S", ".", "-B", bdir, "-G", "Ninja",
         "-DCMAKE_BUILD_TYPE=Release",
         f"-DGOMOKU_ENABLE_AVX512={args.avx512}",
         f"-DGOMOKU_ENABLE_AVXVNNI={args.avxvnni}",
         "-DGOMOKU_ENABLE_LTO=ON",
         "-DGOMOKU_PGO=USE"])
    run(["cmake", "--build", bdir, "--config", "Release"])

    # Verify with ctest
    run(["ctest", "--test-dir", bdir, "--output-on-failure", "-C", "Release"])

    # Benchmark PGO binary vs baseline on 4 real openings x 8 plies @ 500ms 4t
    bench_ops = load_sample_openings(4)
    print("[PGO] Benchmarking PGO vs baseline (4 openings x 8 plies @ 500ms, 4 threads)...", flush=True)
    _, _, nps_pgo, sm_pgo, d_pgo = run_profile_workload(bdir / "gomoku.exe", bench_ops, plies_per_game=8, time_ms=500, threads=4)
    if args.bench_baseline and (ROOT / args.bench_baseline).exists():
        _, _, nps_base, sm_base, d_base = run_profile_workload(ROOT / args.bench_baseline, bench_ops, plies_per_game=8, time_ms=500, threads=4)
        gain = (nps_pgo / max(1e-6, nps_base) - 1.0) * 100.0
        print(f"[PGO] RESULT: baseline={nps_base:.1f}k NPS (d={d_base:.2f}, {sm_base}m) -> "
              f"PGO={nps_pgo:.1f}k NPS (d={d_pgo:.2f}, {sm_pgo}m) [{gain:+.1f}%], total={time.time()-t0:.1f}s", flush=True)
    else:
        print(f"[PGO] RESULT: PGO={nps_pgo:.1f}k NPS (d={d_pgo:.2f}, {sm_pgo}m), total={time.time()-t0:.1f}s", flush=True)


if __name__ == "__main__":
    main()
