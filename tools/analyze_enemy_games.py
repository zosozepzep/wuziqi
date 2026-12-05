"""Extract replayable loss checkpoints without treating engine scores as proofs."""
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import statistics

from game_record import validate_record


def position_case(record, before, label):
    moves = record["moves"][:before]
    case = {"id": f"{record['game_id']}-before-{before+1}-{label}",
            "game_id":record["game_id"], "opening_id":record["opening_id"],
            "size":record["size"], "rules":record["rules"],
            "side":"black" if before%2==0 else "white",
            "black":[[m["row"],m["col"]] for m in moves if m["side"]=="black"],
            "white":[[m["row"],m["col"]] for m in moves if m["side"]=="white"],
            "history":[[m["row"],m["col"]] for m in moves],
            "label":label, "recorded_move":record["moves"][before]}
    if "rules_options" in record:case["rules_options"]=record["rules_options"]
    return case


def analyze(path):
    records=[json.loads(line) for line in path.read_text(encoding="utf-8").splitlines() if line.strip()]
    cases, losses, stats = [], [], []
    for record in records:
        validate_record(record)
        own = [(i,m) for i,m in enumerate(record["moves"]) if m["source"]=="a"]
        stats.extend(m.get("stats",{}) for _,m in own)
        if record["result"]!="b_win" or record["termination"]!="normal":continue
        enemy_alarm = next((i for i,m in enumerate(record["moves"]) if m["source"]=="b" and m.get("stats",{}).get("score",0)>=10000),None)
        own_alarm = next((i for i,m in own if m.get("stats",{}).get("score",0)<=-9000000),None)
        positive = [i for i,m in own if m.get("stats",{}).get("score",0)>=9000000]
        losses.append({"game_id":record["game_id"],"opening_id":record["opening_id"],
            "our_color":"black" if record["black"]=="a" else "white", "plies":len(record["moves"]),
            "enemy_reported_win_ply":None if enemy_alarm is None else enemy_alarm+1,
            "our_reported_loss_ply":None if own_alarm is None else own_alarm+1,
            "our_positive_mate_plies":[i+1 for i in positive]})
        for i in positive:cases.append(position_case(record,i,"positive-mate-in-lost-game"))
        if enemy_alarm is not None:
            earlier = [i for i,_ in own if i<enemy_alarm]
            if earlier:cases.append(position_case(record,earlier[-1],"before-enemy-win-report"))
    depths=[s["depth"] for s in stats if "depth" in s]
    return {"records_sha256":hashlib.sha256(path.read_bytes()).hexdigest(),"games":len(records),
            "losses":losses,"our_depth_median":statistics.median(depths) if depths else None,
            "our_stop_counts":dict(Counter(s.get("stop","unavailable") for s in stats)),
            "our_vcf_counts":dict(Counter(s.get("vcf","unavailable") for s in stats)),"cases":cases}


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("records",type=Path)
    parser.add_argument("--output",type=Path,required=True)
    args=parser.parse_args()
    report=analyze(args.records)
    args.output.parent.mkdir(parents=True,exist_ok=True)
    args.output.write_text(json.dumps(report,indent=2)+"\n",encoding="utf-8")
    print(json.dumps({k:v for k,v in report.items() if k not in ("cases",)},indent=2))


if __name__ == "__main__":main()
