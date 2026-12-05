"""Measure exact threat optimizations with the same executable and search task."""
import argparse
import hashlib
import json
from pathlib import Path
import statistics

from tactics import probe_position
from course_proof import verify


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--probe", type=Path, required=True)
    parser.add_argument("--suite", type=Path, default=Path("tests/positions/course_tactics.json"))
    parser.add_argument("--repeat", type=int, default=5)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.repeat < 1:
        parser.error("repeat must be positive")
    report = {"probe_sha256": hashlib.sha256(args.probe.read_bytes()).hexdigest(),
              "suite_sha256": hashlib.sha256(args.suite.read_bytes()).hexdigest(), "repeat": args.repeat, "cases": []}
    for original in json.loads(args.suite.read_text(encoding="utf-8"))["cases"]:
        for task in ("vcf", "search"):
            if task == "search" and original.get("kind") != "benchmark":
                continue
            modes = {"baseline": (0,1), "fast_queries_filter": (1,0), "cached_queries_filter": (1,1)} if task == "vcf" else {"baseline":(0,1), "optimized":(1,1)}
            expected, item = None, {"id":original["id"], "task":task, "modes":{}}
            for name, (fast, incremental) in modes.items():
                case = {**original, "fast_threats":fast, "vcf_only": task == "vcf"}
                options = [4,4,1,incremental,4 if task == "vcf" else 0,10000,0,0]
                samples = [probe_position(args.probe.resolve(),case,options) for _ in range(args.repeat)]
                for sample in samples:
                    signature = (sample["vcf"], sample["pv"], sample["vcf_nodes"]) if task == "vcf" else (sample["score"],sample["row"],sample["col"],sample["depth"],sample["nodes"])
                    if expected is None:
                        expected = signature
                    if signature != expected:
                        raise ValueError(f"{original['id']} {task} {name}: changed outcome, PV, or visited nodes")
                if task == "vcf" and samples[0]["vcf"] == "win":
                    verify(case,samples[0]["pv"])
                item["modes"][name] = {"median_ms":statistics.median(s["elapsed_ms"] for s in samples), "samples":samples}
            report["cases"].append(item)
            print(original["id"],task,{name:data["median_ms"] for name,data in item["modes"].items()},flush=True)
    args.output.parent.mkdir(parents=True,exist_ok=True)
    args.output.write_text(json.dumps(report,indent=2)+"\n",encoding="utf-8")


if __name__ == "__main__":
    main()
