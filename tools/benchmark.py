"""Ablate optimizations at equal depth; retain counters and repeated timings."""
import argparse
import json
import statistics
from pathlib import Path
from tactics import probe_position


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--probe", type=Path, required=True)
    parser.add_argument("--suite", type=Path, default=Path("tests/positions/suite.json"))
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--repeat", type=int, default=5)
    parser.add_argument("--depth", type=int, default=5)
    parser.add_argument("--window-ordering", type=int, choices=(0, 1), default=1)
    args = parser.parse_args()
    if args.repeat < 1:
        parser.error("repeat must be positive")
    modes = {"reference": [0,0,0], "tt": [4,0,0], "incremental": [4,0,1], "ordered": [4,1,1]}
    report = {"depth": args.depth, "repeat": args.repeat, "vcf_enabled": False, "cases": []}
    for case in json.loads(args.suite.read_text(encoding="utf-8"))["cases"]:
        if case.get("kind") != "benchmark":
            continue
        item = {"id": case["id"], "modes": {}}
        expected_score = None
        for name, mode in modes.items():
            samples = [probe_position(args.probe.resolve(), {**case, "window_ordering": args.window_ordering},
                                      [args.depth, *mode, 0, 0, 0, 0]) for _ in range(args.repeat)]
            scores = {sample["score"] for sample in samples}
            if len(scores) != 1:
                raise ValueError("non-deterministic fixed-depth score")
            score = next(iter(scores))
            if expected_score is None:
                expected_score = score
            if score != expected_score:
                raise ValueError(f"{case['id']}: {name} changed fixed-depth score")
            item["modes"][name] = {"median_ms": statistics.median(s["elapsed_ms"] for s in samples),
                "min_ms": min(s["elapsed_ms"] for s in samples), "max_ms": max(s["elapsed_ms"] for s in samples),
                "samples": samples}
        report["cases"].append(item)
        print(case["id"], {name: result["median_ms"] for name, result in item["modes"].items()}, flush=True)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
