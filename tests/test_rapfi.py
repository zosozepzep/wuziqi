"""Rapfi adapter: option mapping and diagnostic parsing, without the engine."""
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from rapfi_engine import RapfiEngine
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
        before = dict(stats)
        RapfiEngine.parse_message("MESSAGE Depth 6-9 | Eval -272 | Time 1ms | G9 G6 H9", stats)
        self.assertEqual(stats, before)


if __name__ == "__main__":
    unittest.main()
