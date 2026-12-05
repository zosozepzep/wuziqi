import json
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/"tools"))
from tactics import probe_position
from generate_openings import generate
from course_proof import verify

PROBE=Path(sys.argv.pop(1)).resolve()


class ThreatSearchTests(unittest.TestCase):
    def test_vcf_equivalence_on_tactics_and_seeded_openings(self):
        cases=json.loads((ROOT/"tests/positions/course_tactics.json").read_text())["cases"]
        for opening in generate(20,20261110,rules="course2025"):
            cases.append({"id":opening["id"],"size":15,"rules":"course2025","side":"black",
                          "black":opening["moves"][::2],"white":opening["moves"][1::2]})
        pruned=0
        for case in cases:
            samples=[probe_position(PROBE,{**case,"fast_threats":fast,"vcf_only":True},[3,4,1,1,3,10000,0,0]) for fast in (0,1)]
            slow,fast=samples
            with self.subTest(case=case["id"]):
                self.assertEqual((slow["vcf"],slow["pv"],slow["vcf_nodes"]),(fast["vcf"],fast["pv"],fast["vcf_nodes"]))
                self.assertLessEqual(fast["vcf_attack_checks"],slow["vcf_attack_checks"])
                self.assertEqual(fast["threat_checks"],0)
                if fast["vcf"]=="win":
                    verify(case,fast["pv"])
            pruned+=fast["vcf_filtered"]
        self.assertGreater(pruned,100)


if __name__ == "__main__":
    unittest.main()
