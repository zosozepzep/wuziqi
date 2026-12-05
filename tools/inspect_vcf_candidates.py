"""Locate a verified opponent VCF inside the ordinary search's candidate pool."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile


def inspect(probe,case,target):
    cells=[["."]*case["size"] for _ in range(case["size"])]
    for name,symbol in (("black","X"),("white","O")):
        for r,c in case[name]:cells[r][c]=symbol
    text=f"{case['size']} {case['side']} {case['rules']}\n"+"\n".join(map("".join,cells))+"\n"
    with tempfile.NamedTemporaryFile(mode="w",suffix=".pos",delete=False,encoding="ascii") as f:
        f.write(text);path=Path(f.name)
    try:
        data=json.loads(subprocess.check_output([str(probe),str(path)],text=True,timeout=10))
    finally:path.unlink()
    candidate=next((c for c in data["candidates"] if [c["row"],c["col"]]==target),None)
    return {"side":case["side"],"move":target,"candidate":candidate,
            "retained_at_16":candidate is not None and (bool(data["own_wins"] or data["enemy_wins"]) or candidate["rank"]<=16),
            **data}


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("diagnosis",type=Path)
    parser.add_argument("--probe",type=Path,required=True)
    parser.add_argument("--output",type=Path,required=True)
    args=parser.parse_args()
    diagnosis=json.loads(args.diagnosis.read_text())
    case=diagnosis["case"]
    root=[]
    for move in (diagnosis["opponent_vcf_after"]["recorded"]["move"],diagnosis["searches"][-1]["move"]):
        root.append(inspect(args.probe.resolve(),case,move))
    current={**case,"black":list(case["black"]),"white":list(case["white"])}
    current[current["side"]].append(diagnosis["opponent_vcf_after"]["recorded"]["move"])
    current["side"]="white" if current["side"]=="black" else "black"
    line=[]
    for move in diagnosis["opponent_vcf_after"]["recorded"]["pv"]:
        line.append(inspect(args.probe.resolve(),current,move))
        current[current["side"]].append(move)
        current["side"]="white" if current["side"]=="black" else "black"
    report={"probe_sha256":hashlib.sha256(args.probe.read_bytes()).hexdigest(),"root":root,"opponent_line":line}
    args.output.write_text(json.dumps(report,indent=2)+"\n")
    print(json.dumps({key:[{k:v for k,v in item.items() if k!='candidates'} for item in report[key]] for key in ('root','opponent_line')},indent=2))


if __name__ == "__main__":main()
