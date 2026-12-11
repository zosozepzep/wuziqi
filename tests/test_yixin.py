import json
from pathlib import Path
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from arena import resolve_config, run_game, summarize
from engine_process import EngineError
from game_record import validate_record
from yixin_engine import YixinEngine
from line_proof import verify


class YixinTests(unittest.TestCase):
    def test_saved_loss_evidence(self):
        data=json.loads((ROOT/"data/diagnostics/yixin-v052.json").read_text())
        for case in data["cases"]:
            after={**case,"black":list(case["black"]),"white":list(case["white"])}
            after[case["side"]].append(case["bad_move"])
            after["side"]="white" if case["side"]=="black" else "black"
            self.assertEqual(verify(after,case["opponent_vcf"]),case["verified_defenses"])

    def test_independent_vcf_proof_and_counterattack(self):
        case={"size":9,"rules":"freestyle","side":"black", "black":[[4,2],[4,3],[4,4]],"white":[]}
        line=[[4,5],[4,1],[4,6]]
        self.assertGreater(verify(case,line),50)
        case["white"]=[[0,0],[0,1],[0,2],[0,3]]
        with self.assertRaisesRegex(ValueError,"defender can win"):
            verify(case,line)
        case.update(rules="exact-five",black=[[4,0],[4,1],[4,2],[4,4],[4,5]],white=[])
        with self.assertRaisesRegex(ValueError,"does not win"):
            verify(case,[[4,3]])

    def test_safe_time_settings(self):
        settings = YixinEngine.settings({"rules":"freestyle","time_ms":1000})
        self.assertEqual(settings["timeout_turn"],1000)
        self.assertEqual(settings["time_left"],1000000)
        self.assertEqual(settings["pondering"],0)
        self.assertEqual(settings["usedatabase"],0)

    def client(self, fault="none"):
        return YixinEngine([sys.executable, str(ROOT / "tests/fake_yixin.py"), fault], ROOT,
            {"size":5, "rules":"freestyle", "time_ms":10, "hard_timeout_ms":250})

    def test_coordinates_colors_stats_and_shutdown(self):
        engine = self.client()
        try:
            self.assertIn("Fake Yixin", engine.detect())
            engine.request("play 2 4")
            self.assertEqual(engine.board_command(), "BOARD\n3,1,2\nDONE")
            engine.request("play 3 2")
            self.assertEqual(engine.board_command(), "BOARD\n3,1,1\n1,2,2\nDONE")
            response, _ = engine.request("genmove")
            self.assertEqual(response, "MOVE black 1 1 ongoing")
            stats = engine.stats()
            self.assertEqual((stats["depth"], stats["score"], stats["bestline"]), (4,-17,"[A1] [B2]"))
        finally:
            engine.close()
        self.assertEqual(engine.transport.process.returncode, 0)

    def test_faults_and_absolute_deadline_despite_diagnostics(self):
        for fault, reason in (("illegal","illegal_move"),("crash","crash"),("chatter","timeout")):
            with self.subTest(fault=fault):
                engine = self.client(fault)
                try:
                    engine.detect()
                    started = time.perf_counter()
                    with self.assertRaises(EngineError) as error:
                        engine.request("genmove")
                    self.assertEqual(error.exception.reason, reason)
                    self.assertLess(time.perf_counter()-started, 2)
                finally:
                    engine.close()

    def test_arena_integration_and_asset_hash(self):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            config = {"root":str(ROOT), "size":5, "rules":"freestyle", "time_ms":10,
                "hard_timeout_ms":1000, "openings":"unused.json", "engines":{
                "a":{"name":"local", "command":[sys.executable,"tests/fake_engine.py"]},
                "b":{"name":"external", "protocol":"yixin", "command":[sys.executable,"tests/fake_yixin.py"],
                     "assets":["tests/fake_yixin.py"]}}}
            path = folder/"config.json"
            path.write_text(json.dumps(config))
            resolved = resolve_config(path)
            self.assertEqual(len(resolved["engines"]["b"]["asset_sha256"]["tests/fake_yixin.py"]),64)
            for color in ("a","b"):
                record = run_game(resolved,{"id":"empty","family":"empty","moves":[]},color,color,folder)
                validate_record(record)
                self.assertEqual(record["termination"],"normal")
                self.assertIn("Fake Yixin",record["identities"]["b"])

    def test_pass_resign_draw_notice_and_strict_protocol_errors(self):
        engine = self.client("pass_resign")
        try:
            engine.detect()
            response, _ = engine.request("genmove")
            self.assertEqual(response, "RESIGN black")
        finally:
            engine.close()

        engine = self.client("draw_notice")
        try:
            engine.detect()
            response, _ = engine.request("genmove")
            self.assertEqual(response, "MOVE black 1 1 ongoing")
            stats = engine.stats()
            self.assertEqual(stats["depth"], 4)
        finally:
            engine.close()

        engine = self.client("draw_double_blank")
        try:
            engine.detect()
            engine.request("genmove")
            with self.assertRaises(EngineError) as error:
                engine.stats()
            self.assertEqual(error.exception.reason, "protocol_error")
        finally:
            engine.close()

        for fault in ("unexpected_blank", "unexpected_neg"):
            with self.subTest(fault=fault):
                engine = self.client(fault)
                try:
                    engine.detect()
                    with self.assertRaises(EngineError) as error:
                        engine.request("genmove")
                    self.assertEqual(error.exception.reason, "protocol_error")
                finally:
                    engine.close()

    def test_arena_resign_and_draw_notice_fair_scoring(self):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)

            def play_case(fault, black, draw_white_wins):
                config = {"root": str(ROOT), "size": 5, "rules": "freestyle", "time_ms": 10,
                    "hard_timeout_ms": 1000, "draw_white_wins": draw_white_wins, "openings": "unused.json",
                    "engines": {
                        "a": {"name": "local", "command": [sys.executable, "tests/fake_engine.py"]},
                        "b": {"name": "external", "protocol": "yixin",
                              "command": [sys.executable, "tests/fake_yixin.py", fault]}}}
                path = folder / f"config-{fault}-{black}-{int(draw_white_wins)}.json"
                path.write_text(json.dumps(config))
                resolved = resolve_config(path)
                record = run_game(resolved, {"id": "o1", "family": "f1", "moves": []}, black,
                                  f"{fault}-{black}-{int(draw_white_wins)}", folder)
                validate_record(record)
                return record

            resign_records = []
            for black in ("a", "b"):
                rec = play_case("pass_resign", black, True)
                self.assertEqual(rec["termination"], "resign")
                self.assertEqual(rec["result"], "a_win")
                self.assertEqual(rec["resigned_engine"], "b")
                self.assertFalse(rec["trainable"])
                with self.assertRaises(ValueError):
                    validate_record(dict(rec, result="b_win"))
                resign_records.append(rec)

            # Trailing "MESSAGE It's a draw\n\n" must not abort the game; play continues to normal end.
            for black in ("a", "b"):
                rec = play_case("draw_notice", black, True)
                self.assertEqual(rec["termination"], "normal")
                self.assertTrue(rec["trainable"])

            summary = summarize(resign_records)
            self.assertEqual(summary["a_win"], 2)
            self.assertEqual(summary["normal_games"], 2)
            self.assertEqual(summary["termination_counts"], {"resign": 2})


if __name__ == "__main__":
    unittest.main()
