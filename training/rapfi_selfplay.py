"""Run Rapfi self-play in several processes and collect labelled positions.

Rapfi plays both sides from the given openings under renju rules (verified
equal to the course forbidden-move rules) and writes, for every position, the
move it chose, its evaluation and the final result. Rapfi stays an external
program: nothing of it is linked into or shipped with the engine.
"""
import argparse
import hashlib
import json
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ASSETS = ("config.toml", "mix9svqrenju_bs15_black.bin.lz4", "mix9svqrenju_bs15_white.bin.lz4")


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--openings", required=True, help="text file, one Rapfi position string per line")
    parser.add_argument("--out", required=True)
    parser.add_argument("--procs", type=int, default=8)
    parser.add_argument("--games", type=int, default=0, help="default: one game per opening")
    parser.add_argument("--mean-nodes", type=int, default=20000)
    parser.add_argument("--engine", default=str(ROOT / "enemy/rapfi/pbrain-rapfi-windows-avx2.exe"))
    args = parser.parse_args()
    engine = Path(args.engine).resolve()
    out = Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    with open(args.openings, encoding="ascii") as stream:
        openings = [line.strip() for line in stream if line.strip()]
    games = args.games or len(openings)
    started = time.time()
    jobs, commands = [], []
    for index in range(args.procs):
        part = openings[index::args.procs]
        count = games // args.procs + (index < games % args.procs)
        if not part or not count:
            continue
        book = out / f"openings-{index:02d}.txt"
        # Rapfi reads opening strings in lower case only; its output is upper case.
        book.write_text("\n".join(part).lower() + "\n", encoding="ascii")
        shard = out / f"shard-{index:02d}.txt"
        if shard.exists():
            sys.exit(f"{shard} exists; choose an empty output directory")
        command = [str(engine), "selfplay", "-n", str(count), "-o", str(shard), "--output-type", "txt",
                   "-r", "renju", "-s", "15", "--boardsize-min", "15", "--boardsize-max", "15",
                   "--opening", str(book), "--mean-nodes", str(args.mean_nodes),
                   "--var-nodes", str(args.mean_nodes // 10), "--min-nodes", str(args.mean_nodes // 4), "-q"]
        commands.append(command)
        log = open(out / f"log-{index:02d}.txt", "w")
        jobs.append((subprocess.Popen(command, cwd=engine.parent, stdout=log, stderr=subprocess.STDOUT), log))
    codes = []
    for job, log in jobs:
        codes.append(job.wait())
        log.close()
    manifest = {
        "engine": engine.name, "engine_sha256": sha256(engine),
        "asset_sha256": {name: sha256(engine.parent / name) for name in ASSETS},
        "openings": Path(args.openings).name, "openings_sha256": sha256(args.openings),
        "opening_count": len(openings), "games": games, "procs": args.procs, "mean_nodes": args.mean_nodes,
        "commands": [[Path(word).name if Path(word).is_absolute() else word for word in command]
                     for command in commands],
        "exit_codes": codes, "seconds": round(time.time() - started, 1),
        "started": time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(started)),
    }
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({key: manifest[key] for key in ("games", "seconds", "exit_codes")}))
    return 1 if any(codes) else 0


if __name__ == "__main__":
    sys.exit(main())
