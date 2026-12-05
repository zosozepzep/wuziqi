import copy
import json
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from check_course_rules import transform
from course_proof import verify
from tactics import probe_position

PROBE = Path(sys.argv.pop(1)).resolve()


class CourseVcfTests(unittest.TestCase):
    def test_all_symmetries_and_every_defender(self):
        cases = json.loads((ROOT / "tests/positions/course_tactics.json").read_text())["cases"][:2]
        for case in cases:
            for symmetry in range(8):
                rotated = copy.deepcopy(case)
                for key in ("black", "white", "acceptable"):
                    rotated[key] = [list(transform(move, symmetry)) for move in case[key]]
                result = probe_position(PROBE, rotated, [4,4,1,1,8,2000,0,0])
                self.assertEqual(result["vcf"], "win")
                self.assertIn([result["row"], result["col"]], rotated["acceptable"])
                self.assertGreaterEqual(len(result["pv"]), rotated["min_pv"])
                self.assertGreater(verify(rotated, result["pv"]), 100)

    def test_checker_rejects_escape_counterwin_and_forbidden_defense(self):
        cases = json.loads((ROOT / "tests/positions/course_tactics.json").read_text())["cases"][:2]
        line = [[7,7],[7,9],[8,7],[4,7],[9,7]]
        self.assertGreater(verify(cases[0], line), 100)
        altered = copy.deepcopy(line)
        altered[1] = [1,0]
        with self.assertRaises(ValueError):
            verify(cases[0], altered)
        with self.assertRaises(ValueError):
            verify(cases[0], line[:1])
        counter = copy.deepcopy(cases[0])
        counter["white"] += [[0,1],[0,3]]
        with self.assertRaises(ValueError):
            verify(counter, line)
        with self.assertRaises(ValueError):
            verify(cases[1], [[6,6],[7,7],[0,0]])


if __name__ == "__main__":
    unittest.main()
