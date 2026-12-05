"""Reanalyze a recorded loss checkpoint with local search and both VCF sides."""
import argparse
import hashlib
import json
from pathlib import Path

from engine_process import Engine
from tactics import probe_position
from line_proof import verify


def search(binary, case, milliseconds, candidates):
    command=[str(binary),"--mode","protocol","--rules",case["rules"],"--size",str(case["size"]),
             "--depth","12","--time-ms",str(milliseconds),"--candidates",str(candidates)]
    if case["rules"]=="course2025":
        options=case.get("rules_options",{})
        command += ["--center-first",str(int(options.get("center_first",True))),
                    "--white-opening",options.get("white_opening","any")]
    engine=Engine(command,Path.cwd(),milliseconds+2000)
    try:
        engine.detect()
        for r,c in case["history"]:
            response,_=engine.request(f"play {r+1} {c+1}")
            if not response.startswith("OK "):raise ValueError(response)
        line,wall=engine.request("analyze")
        fields=line.split()
        if fields[0]!="BEST":raise ValueError(line)
        return {"move":[int(fields[2])-1,int(fields[3])-1],"wall_ms":wall,**engine.stats()}
    finally:engine.close()


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("analysis",type=Path)
    parser.add_argument("--case",required=True)
    parser.add_argument("--engine",type=Path,required=True)
    parser.add_argument("--probe",type=Path,required=True)
    parser.add_argument("--output",type=Path,required=True)
    args=parser.parse_args()
    case=next(c for c in json.loads(args.analysis.read_text())["cases"] if c["id"]==args.case)
    report={"case":case,"engine_sha256":hashlib.sha256(args.engine.read_bytes()).hexdigest(),
            "probe_sha256":hashlib.sha256(args.probe.read_bytes()).hexdigest(),"searches":[]}
    for ms,candidates in [(1000,16),(5000,16),(5000,0)]:
        sample=search(args.engine.resolve(),case,ms,candidates)
        report["searches"].append({"time_ms":ms,"candidates":candidates,**sample})
        print(ms,candidates,sample,flush=True)
    before={**case,"vcf_only":True}
    report["own_vcf_before"]=probe_position(args.probe.resolve(),before,[12,4,1,1,12,100000,0,2000])
    if report["own_vcf_before"]["vcf"]=="win":
        report["own_vcf_before"]["verified_defenses"]=verify(before,report["own_vcf_before"]["pv"])
    variants=[("recorded",[case["recorded_move"]["row"],case["recorded_move"]["col"]])]
    variants += [(f"search-{i}",s["move"]) for i,s in enumerate(report["searches"])]
    report["opponent_vcf_after"]={}
    for label,move in variants:
        after={**before,"black":list(case["black"]),"white":list(case["white"]),
               "side":"white" if case["side"]=="black" else "black"}
        after[case["side"]].append(move)
        proof=probe_position(args.probe.resolve(),after,[12,4,1,1,12,100000,0,2000])
        if proof["vcf"]=="win":proof["verified_defenses"]=verify(after,proof["pv"])
        report["opponent_vcf_after"][label]={"move":move,**proof}
    args.output.parent.mkdir(parents=True,exist_ok=True)
    args.output.write_text(json.dumps(report,indent=2)+"\n",encoding="utf-8")
    print('own VCF:',report['own_vcf_before']['vcf'])
    print('opponent VCF:',{k:v['vcf'] for k,v in report['opponent_vcf_after'].items()})


if __name__ == "__main__":main()
