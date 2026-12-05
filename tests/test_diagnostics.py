"""Acceptance for the two Yixin losses saved in data/diagnostics/yixin-v052.json."""
import json
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from tactics import probe_position

PROBE = Path(sys.argv.pop(1)).resolve()
FREESTYLE, COURSE = json.loads((ROOT / "data/diagnostics/yixin-v052.json").read_text(encoding="utf-8"))["cases"]
MATE = 5_000_000


def probe(case, vcf_depth, **switches):
    # depth tt ordering incremental vcf_depth vcf_nodes nodes time_ms
    return probe_position(PROBE, {**case, **switches}, [12, 4, 1, 1, vcf_depth, 1000, 0, 1000])


class Diagnostics(unittest.TestCase):
    def test_switches_off_reproduce_v052(self):
        off = dict(window_ordering=0, keep_fours=0, verify_wins=0)
        result = probe(FREESTYLE, 8, **off)
        self.assertEqual([result["row"], result["col"]], FREESTYLE["bad_move"])
        self.assertGreater(result["score"], MATE)
        self.assertGreater(probe(COURSE, 0, **off)["score"], MATE)

    def test_candidate_fix_alone(self):
        only = dict(window_ordering=1, keep_fours=1, verify_wins=0)
        result = probe(FREESTYLE, 8, **only)
        self.assertNotEqual([result["row"], result["col"]], FREESTYLE["bad_move"])
        self.assertLess(result["score"], MATE)
        self.assertLess(probe(COURSE, 0, **only)["score"], MATE)

    def test_keep_fours_without_window_ordering(self):
        only = dict(window_ordering=0, keep_fours=1, verify_wins=0)
        result = probe(FREESTYLE, 8, **only)
        self.assertGreater(result["kept_fours"], 0)
        self.assertNotEqual([result["row"], result["col"]], FREESTYLE["bad_move"])
        self.assertLess(result["score"], MATE)
        self.assertLess(probe(COURSE, 0, **only)["score"], MATE)


    def test_verification_alone_rejects_the_bad_move(self):
        # Verification only removes moves an opponent VCF refutes. The v0.5.2
        # candidate cut can still claim a win for another move, so no score
        # bound is asserted here; test_defaults_meet_the_spec covers that.
        only = dict(window_ordering=0, keep_fours=0, verify_wins=1)
        result = probe(FREESTYLE, 8, **only)
        self.assertNotEqual([result["row"], result["col"]], FREESTYLE["bad_move"])
        self.assertGreaterEqual(result["verify_rejections"], 1)
        course = probe(COURSE, 0, **only)
        self.assertLess(course["score"], MATE)          # every reply loses; no positive mate may be reported
        self.assertGreaterEqual(course["verify_rejections"], 1)

    def test_defaults_meet_the_spec(self):
        result = probe(FREESTYLE, 8)
        self.assertNotEqual([result["row"], result["col"]], FREESTYLE["bad_move"])
        self.assertLess(result["score"], MATE)
        self.assertLess(probe(COURSE, 0)["score"], MATE)

    def test_budget_is_respected(self):
        for case, vcf in ((FREESTYLE, 8), (COURSE, 0)):
            for switches in ({}, dict(window_ordering=0, keep_fours=0, verify_wins=1)):
                result = probe_position(PROBE, {**case, **switches}, [12, 4, 1, 1, vcf, 1000, 0, 300])
                self.assertLessEqual(result["elapsed_ms"], 400)


if __name__ == "__main__":
    unittest.main()
