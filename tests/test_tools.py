import copy
import json
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from arena import run_game, summarize, resolve_config
from game_record import Position, validate_record
from generate_openings import generate, family


class ToolTests(unittest.TestCase):
    def config(self, directory, fault="none", limit=25):
        data = {"root": str(ROOT), "size": 5, "rules": "freestyle", "seed": 17,
                "time_ms": 0, "depth": 1, "nodes": 1, "max_moves": limit,
                "hard_timeout_ms": 300, "openings": "unused.json",
                "engines": {
                    "a": {"name": "mock-a", "command": [sys.executable, str(ROOT / "tests/fake_engine.py"), "--fault", fault]},
                    "b": {"name": "mock-b", "command": [sys.executable, str(ROOT / "tests/fake_engine.py")]}}}
        path = directory / "config.json"
        path.write_text(json.dumps(data), encoding="utf-8")
        return resolve_config(path)

    def play(self, fault="none", limit=25):
        with tempfile.TemporaryDirectory(prefix="gomoku-test-") as directory:
            folder = Path(directory)
            record = run_game(self.config(folder, fault, limit), {"id":"empty", "family":"empty", "moves":[]}, "a", "test", folder)
            validate_record(record)
            return record

    def test_normal_game_and_replay(self):
        record = self.play()
        self.assertEqual(record["termination"], "normal")
        self.assertTrue(record["trainable"])
        broken = copy.deepcopy(record)
        broken["position_sha256"] = "wrong"
        with self.assertRaises(ValueError):
            validate_record(broken)
        broken = copy.deepcopy(record)
        broken["moves"][0]["side"] = "white"
        with self.assertRaises(ValueError):
            validate_record(broken)

    def test_failures_are_forfeits_not_training_games(self):
        for fault, reason in (("timeout", "timeout"), ("crash", "crash"), ("illegal", "illegal_move"), ("oversize", "protocol_error")):
            with self.subTest(fault=fault):
                record = self.play(fault)
                self.assertEqual(record["termination"], reason)
                self.assertEqual(record["result"], "b_win")
                self.assertFalse(record["trainable"])

    def test_stderr_does_not_block_protocol(self):
        self.assertEqual(self.play("stderr")["termination"], "normal")

    def test_truncation_is_not_draw(self):
        record = self.play(limit=3)
        self.assertEqual(record["result"], "incomplete")
        self.assertEqual(record["termination"], "move_limit")
        self.assertFalse(record["trainable"])
        summary = summarize([record])
        self.assertEqual(summary["draw"], 0)
        self.assertIsNone(summary["a_score_rate"])

    def test_draw_white_wins_scoring(self):
        from arena import final_result
        self.assertEqual(final_result("draw", "a", "b", False), "draw")
        self.assertEqual(final_result("draw", "a", "b", True), "b_win")
        self.assertEqual(final_result("black_win", "a", "b", True), "a_win")
        self.assertEqual(final_result("white_win", "b", "a", False), "a_win")

    def test_engine_outcome_tolerates_draw_rule(self):
        from arena import outcome_matches
        self.assertTrue(outcome_matches("white_win", "draw", True))
        self.assertFalse(outcome_matches("white_win", "draw", False))
        self.assertTrue(outcome_matches("draw", "draw", True))
        self.assertFalse(outcome_matches("black_win", "draw", True))
        self.assertTrue(outcome_matches("ongoing", "ongoing", True))
        self.assertFalse(outcome_matches("white_win", "ongoing", True))

    def drawn_record(self):
        # 5x5 freestyle board with no five: rows alternate BBWWB / WWBBW style blocks.
        rows = ["XXOOX", "OOXXO", "XXOXX", "OOXOO", "XOXOX"]
        black = [(r, c) for r in range(5) for c in range(5) if rows[r][c] == "X"]
        white = [(r, c) for r in range(5) for c in range(5) if rows[r][c] == "O"]
        position, moves = Position(5, "freestyle"), []
        for index in range(25):
            row, col = (black if index % 2 == 0 else white)[index // 2]
            moves.append({"side": position.side_name, "row": row, "col": col, "wall_ms": 1.0,
                          "source": "a" if index % 2 == 0 else "b"})
            position.play(row, col)
        self.assertEqual(position.result, "draw")
        return {"schema_version": 1, "size": 5, "rules": "freestyle", "black": "a", "white": "b", "moves": moves,
                "opening_family": "fixture",
                "position_sha256": position.digest(), "board_result": "draw", "result": "draw",
                "termination": "normal", "trainable": True}

    def test_records_validate_with_and_without_draw_rule(self):
        record = self.drawn_record()
        validate_record(record)                      # legacy record, no draw_white_wins field
        scored = dict(record, draw_white_wins=True, result="b_win")
        validate_record(scored)
        with self.assertRaises(ValueError):
            validate_record(dict(record, result="b_win"))
        with self.assertRaises(ValueError):
            validate_record(dict(record, draw_white_wins=True))
        self.assertEqual(summarize([scored])["b_win"], 1)

    def match(self, jobs):
        from arena import run_match
        with tempfile.TemporaryDirectory(prefix="gomoku-test-") as directory:
            folder = Path(directory)
            openings = [{"id": f"o{index}", "family": f"f{index}", "moves": [[index, 0]]} for index in range(4)]
            (folder / "openings.json").write_text(json.dumps({"schema_version": 1, "size": 5, "rules": "freestyle",
                                                               "openings": openings}), encoding="utf-8")
            config = self.config(folder)
            config["openings"] = str(folder / "openings.json")
            summary = run_match(config, folder / "out", jobs=jobs)
            records = [json.loads(line) for line in (folder / "out/games.jsonl").read_text(encoding="utf-8").splitlines()]
            rows = (folder / "out/moves.csv").read_text(encoding="utf-8").splitlines()
            logs = sorted(path.name for path in (folder / "out/logs").iterdir())
            return summary, records, rows, logs

    def test_parallel_jobs_keep_order_and_counts(self):
        serial, parallel = self.match(1), self.match(3)
        self.assertEqual(len(serial[1]), 8)
        self.assertEqual([r["game_id"] for r in parallel[1]], [r["game_id"] for r in serial[1]])
        self.assertEqual([[(m["row"], m["col"]) for m in r["moves"]] for r in parallel[1]],
                         [[(m["row"], m["col"]) for m in r["moves"]] for r in serial[1]])
        self.assertEqual([row.split(",")[:6] for row in parallel[2]], [row.split(",")[:6] for row in serial[2]])
        self.assertEqual(parallel[3], serial[3])
        self.assertEqual(parallel[0]["games"], serial[0]["games"])
        self.assertEqual(parallel[0]["termination_counts"], serial[0]["termination_counts"])

    def test_jobs_range(self):
        import subprocess
        for bad in ("0", "5"):
            result = subprocess.run([sys.executable, str(ROOT / "tools/arena.py"), "--config", "missing.json",
                                     "--output", "unused", "--jobs", bad], capture_output=True, text=True)
            self.assertEqual(result.returncode, 2)
            self.assertIn("--jobs must be in 1..4", result.stderr)

    def test_referee_exact_five(self):
        for rules, expected in (("freestyle", "black_win"), ("exact-five", "ongoing")):
            position = Position(9, rules)
            for black, white in zip(((4,0),(4,1),(4,2),(4,4),(4,5)), ((0,0),(0,2),(0,4),(0,6),(1,8))):
                position.play(*black)
                position.play(*white)
            self.assertEqual(position.play(4,3), expected)

    def test_opening_reproducibility_and_split(self):
        first = generate(20, 37)
        self.assertEqual(first, generate(20, 37))
        self.assertEqual(len({o["family"] for o in first}), 20)
        second = generate(20, 37, exclude=[o["family"] for o in first])
        self.assertTrue({o["family"] for o in first}.isdisjoint(o["family"] for o in second))
        moves = first[0]["moves"]
        self.assertEqual(family(moves, 15), family([[14-c, r] for r,c in moves], 15))
        dev = json.loads((ROOT / "data/openings/dev.json").read_text())["openings"]
        heldout = json.loads((ROOT / "data/openings/heldout.json").read_text())["openings"]
        self.assertTrue({family(o["moves"],15) for o in dev}.isdisjoint(family(o["moves"],15) for o in heldout))


if __name__ == "__main__":
    unittest.main()
