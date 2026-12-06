"""Rapfi adapter: option mapping and diagnostic parsing, without the engine."""
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from rapfi_engine import RapfiEngine
import balanced_openings
from yixin_engine import YixinEngine


class RapfiAdapterTests(unittest.TestCase):
    def config(self, rules="course2025", **extra):
        return {"size": 15, "rules": rules, "time_ms": 1000, **extra}

    def test_rule_numbers_follow_gomocup_not_yixin(self):
        self.assertEqual(RapfiEngine.settings(self.config("freestyle"))["rule"], 0)
        self.assertEqual(RapfiEngine.settings(self.config("exact-five"))["rule"], 1)
        self.assertEqual(RapfiEngine.settings(self.config("course2025"))["rule"], 4)
        self.assertEqual(YixinEngine.settings(self.config("course2025"))["rule"], 2)

    def test_resources_and_draw_rule(self):
        settings = RapfiEngine.settings(self.config(draw_white_wins=True), {"thread_num": 1, "max_node": 5000})
        self.assertEqual(settings["timeout_turn"], 1000)
        self.assertEqual(settings["thread_num"], 1)
        self.assertEqual(settings["max_node"], 5000)
        self.assertEqual(settings["draw_result"], 2)
        self.assertNotIn("draw_result", RapfiEngine.settings(self.config()))
        self.assertNotIn("hash_size", settings)
        with self.assertRaises(ValueError):
            RapfiEngine.settings(self.config(), {"hash_size": 1})
        with self.assertRaises(ValueError):
            RapfiEngine.settings(self.config(time_ms=0))

    def test_summary_line_is_parsed(self):
        stats = {}
        RapfiEngine.parse_message("MESSAGE Speed 470K | Depth 9-15 | Eval -210 | Node 4230 | Time 9ms", stats)
        self.assertEqual(stats, {"depth": 9, "selective_depth": 15, "score": "-210", "nodes": 4230, "elapsed_ms": 9})
        RapfiEngine.parse_message("MESSAGE Speed 1.2M | Depth 21-30 | Eval +M7 | Node 1200000 | Time 990ms", stats)
        self.assertEqual(stats["score"], "+M7")
        self.assertEqual(stats["nodes"], 1200000)
        RapfiEngine.parse_message("MESSAGE Speed 359K | Depth 14-25 | Eval -37 | Node 23K | Time 66ms", stats)
        self.assertEqual((stats["nodes"], stats["score"], stats["depth"]), (23000, "-37", 14))
        RapfiEngine.parse_message("MESSAGE Speed 1.1M | Depth 20-31 | Eval 12 | Node 1.5M | Time 990ms", stats)
        self.assertEqual(stats["nodes"], 1500000)
        before = dict(stats)
        RapfiEngine.parse_message("MESSAGE Depth 6-9 | Eval -272 | Time 1ms | G9 G6 H9", stats)
        self.assertEqual(stats, before)


class BalancedOpenings(unittest.TestCase):
    def test_score_is_seen_from_black(self):
        self.assertEqual(balanced_openings.black_score("120", 4), 120)    # black to move
        self.assertEqual(balanced_openings.black_score("120", 3), -120)   # white to move
        self.assertEqual(balanced_openings.black_score("-45", 5), 45)
        self.assertIsNone(balanced_openings.black_score("+M19", 4))
        self.assertIsNone(balanced_openings.black_score("-M8", 3))

    def test_candidates_are_distinct_legal_and_repeatable(self):
        first = [item for item, _ in zip(balanced_openings.candidates(5, []), range(40))]
        again = [item for item, _ in zip(balanced_openings.candidates(5, []), range(40))]
        self.assertEqual(first, again)
        self.assertEqual(len({identifier for identifier, _ in first}), 40)
        for _, moves in first:
            self.assertEqual(moves[0], [7, 7])
            self.assertTrue(3 <= len(moves) <= 6)
        skipped = [item for item, _ in zip(balanced_openings.candidates(5, [first[0][0]]), range(5))]
        self.assertNotIn(first[0][0], [identifier for identifier, _ in skipped])


if __name__ == "__main__":
    unittest.main()
