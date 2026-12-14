"""Openings for Rapfi self-play and the parser of its labelled output.

The fixture tests/fixtures/rapfi-selfplay-sample.txt is six real Rapfi games:
  pbrain-rapfi-windows-avx2.exe selfplay -n 6 -o sample.txt --output-type txt
    -r renju -s 15 --boardsize-min 15 --boardsize-max 15 --opening op.txt
    --mean-nodes 20000 --var-nodes 2000 --min-nodes 5000 -q
with op.txt holding h8i9h10, h8h9j10g7 and h8g7i7j6i9k8, followed by two bad
lines added by hand: one cut off mid-line and one with an impossible position.
"""
import json
import os
import sys
import tempfile
import unittest

import numpy as np

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
sys.path.insert(0, ROOT)
from training import dataset, openings

SAMPLE = os.path.join(ROOT, "tests", "fixtures", "rapfi-selfplay-sample.txt")


def load():
    stats = {"bad_lines": 0}
    with open(SAMPLE, encoding="ascii") as stream:
        return list(dataset.games(stream, stats)), stats


class Openings(unittest.TestCase):
    def test_coordinates(self):
        self.assertEqual(openings.to_rapfi([(7, 7), (8, 6)]), "H8G9")
        self.assertEqual(openings.to_rapfi([(0, 0), (14, 14)]), "A1O15")
        moves = [(7, 7), (0, 14), (14, 0), (9, 10)]
        self.assertEqual(openings.from_rapfi(openings.to_rapfi(moves)), moves)
        for bad in ("H0", "P3", "H16", "h8", "H8G"):
            with self.assertRaises(ValueError):
                openings.from_rapfi(bad)

    def test_random_openings(self):
        first = openings.random_openings(200, 1)
        self.assertEqual(first, openings.random_openings(200, 1))
        self.assertNotEqual(first, openings.random_openings(200, 2))
        self.assertEqual(len(set(first)), 200)
        for text in first:
            moves = openings.from_rapfi(text)
            self.assertEqual(moves[0], (7, 7))
            self.assertTrue(3 <= len(moves) <= 8)
            position = openings.Position(15, "course2025", openings.COURSE)
            for row, col in moves:
                position.play(row, col)
            self.assertEqual(position.result, "ongoing")


class Records(unittest.TestCase):
    def test_white_games_give_more_starts_and_abnormal_games_none(self):
        def game(white, termination, shift):
            moves = [{"row": 7, "col": 7}] + [{"row": (i * 7 + shift) % 15, "col": (i * 3 + shift) % 14}
                                              for i in range(1, 30)]
            return {"rules": "course2025", "termination": termination, "moves": moves,
                    "white": white, "black": "b" if white == "a" else "a"}
        records = [game("a", "normal", 0), game("b", "normal", 1), game("a", "timeout", 2)]
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "games.jsonl")
            with open(path, "w", encoding="utf-8") as stream:
                stream.write("".join(json.dumps(record) + "\n" for record in records))
            starts = openings.from_records([path], 2, 1, white="a", white_per_game=5)
            self.assertEqual(len(openings.from_records([path], 2, 1)), 4)
        self.assertEqual(len(starts), 7)
        full = [openings.to_rapfi([(m["row"], m["col"]) for m in record["moves"]]) for record in records]
        counts = [0, 0, 0]
        for text in starts:
            self.assertTrue(6 <= len(openings.from_rapfi(text)) <= 26)
            owner = [index for index in range(3) if full[index].startswith(text)]
            self.assertEqual(len(owner), 1)
            counts[owner[0]] += 1
        self.assertEqual(counts, [5, 2, 0])


class Parsing(unittest.TestCase):
    def test_lines(self):
        sample = dataset.parse_line("15,Renju,H8G9H10,2,H9(-221)\n")
        self.assertEqual(sample.moves, [(7, 7), (8, 6), (9, 7)])
        self.assertEqual((sample.result, sample.move, sample.eval), (2, (8, 7), -221))
        self.assertIsNone(dataset.parse_line("15,Renju,H8G9H10,2,H9(-22"))
        self.assertIsNone(dataset.parse_line("15,Renju,H8H8,0,I9(5)"))
        self.assertIsNone(dataset.parse_line("15,Renju,H8G9,0,H8(5)"))
        self.assertIsNone(dataset.parse_line("15,Freestyle,H8G9,0,H9(5)"))
        self.assertIsNone(dataset.parse_line("15,Renju,H8G9,3,H9(5)"))
        self.assertEqual(dataset.parse_line("15,Renju,H8,0,H9(-99999)").eval, -30000)

    def test_multipv_lines(self):
        sample = dataset.parse_line("15,Renju,H8I8J9,0,H9(-187)|I10(-248)|J10(-283)|I9(-29970)|K9(-319)\n")
        self.assertIsNotNone(sample)
        self.assertEqual(sample.move, (8, 7))
        self.assertEqual(sample.eval, -187)
        self.assertEqual(len(sample.top_moves), 5)
        self.assertEqual(sample.top_moves[1], (9, 8))
        self.assertEqual(sample.top_evals[3], -29970)
        # Duplicate or occupied secondary candidates are filtered out cleanly
        dedup = dataset.parse_line("15,Renju,H8I8,2,J9(100)|H8(50)|J9(40)|K9(30)")
        self.assertEqual(dedup.top_moves, ((8, 9), (8, 10)))
        self.assertEqual(dedup.top_evals, (100, 30))

    def test_sample_file(self):
        games, stats = load()
        self.assertEqual(stats["bad_lines"], 2)
        self.assertEqual(len(games), 6)
        for game in games:
            self.assertIsNone(dataset.check_game(game))
            wins = [dataset.to_move_wins(sample) for sample in game]
            for before, after in zip(wins, wins[1:]):
                self.assertEqual(before, 1 - after)
            if game[-1].eval > 29000:
                self.assertEqual(wins[-1], 1)

    def test_draw_counts_for_white(self):
        black_to_move = dataset.parse_line("15,Renju,H8G9,1,H9(0)")
        white_to_move = dataset.parse_line("15,Renju,H8G9H10,1,H9(0)")
        self.assertEqual(dataset.to_move_wins(black_to_move), 0)
        self.assertEqual(dataset.to_move_wins(white_to_move), 1)

    def test_rule_disagreement_rejects_the_game(self):
        # I9 is a double three for black: H9 . K9 on the row, I8 and I10 on the column.
        text = "H8A1H9A15K9O1I8O15I10A8"
        game = [dataset.parse_line(f"15,Renju,{text},2,I9(100)")]
        self.assertEqual(dataset.check_game(game), "illegal_move")
        game = [dataset.parse_line("15,Renju,H8G9H10,2,H9(1)"), dataset.parse_line("15,Renju,H8G9H10H9,2,I9(1)")]
        self.assertEqual(dataset.check_game(game), "inconsistent_result")
        self.assertEqual(dataset.check_game([dataset.parse_line("15,Renju,G8H9,0,I9(1)")]), "illegal_opening")


class Building(unittest.TestCase):
    def test_build(self):
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "data.npz")
            stats = dataset.build([SAMPLE, SAMPLE], path, val_fraction=0.5, seed=3)
            with np.load(path) as archive:
                data = {key: archive[key] for key in archive.files}
            games, _ = load()
            count = sum(len(game) for game in games)
            self.assertEqual(stats["games"], 12)
            self.assertEqual(stats["bad_lines"], 4)
            self.assertEqual(stats["samples"], len(data["move"]))
            self.assertEqual(stats["duplicates"] + stats["samples"], 2 * count)
            self.assertLessEqual(stats["samples"], count)
            self.assertEqual(data["board"].shape[1:], (15, 15))
            keys = {(board.tobytes(), int(side)) for board, side in zip(data["board"], data["side"])}
            self.assertEqual(len(keys), len(data["side"]))
            for game in np.unique(data["game"]):
                self.assertEqual(len(set(data["split"][data["game"] == game].tolist())), 1)
            self.assertEqual(len(set(data["split"].tolist())), 2)
            for board, side, move in zip(data["board"], data["side"], data["move"]):
                stones = int((board == 1).sum()), int((board == 2).sum())
                self.assertEqual(side, 1 if stones[0] == stones[1] else 2)
                self.assertEqual(board[move // 15, move % 15], 0)
            first = games[0][0]
            self.assertEqual(int(data["result"][0]), dataset.to_move_wins(first))
            self.assertEqual(int(data["move"][0]), first.move[0] * 15 + first.move[1])

    def test_max_mate_tail_and_exclude_npz_and_eval_leak(self):
        with tempfile.TemporaryDirectory() as folder:
            full_path = os.path.join(folder, "full.npz")
            capped_path = os.path.join(folder, "capped.npz")
            s_full = dataset.build([SAMPLE], full_path, val_fraction=0.2, seed=3)
            s_cap = dataset.build([SAMPLE], capped_path, val_fraction=0.2, seed=3, max_mate_tail=2)
            self.assertGreater(s_cap["mate_tail_skipped"], 0)
            self.assertEqual(s_cap["samples"] + s_cap["mate_tail_skipped"], s_full["samples"])

            # Excluding full_path removes all duplicate positions from a second build.
            with self.assertRaises(ValueError):
                dataset.build([SAMPLE], os.path.join(folder, "empty.npz"), exclude_npzs=[full_path])

            # Excluding an eval opening D4 family (rotation/reflection of H8I9H10) blocks that game.
            eval_json = os.path.join(folder, "eval.json")
            # H8=(7,7), I9=(8,8), H10=(9,7) mirrored horizontally -> (7,7), (8,6), (9,7)
            with open(eval_json, "w", encoding="utf-8") as f:
                json.dump({"openings": [{"moves": [[7, 7], [8, 6], [9, 7]]}]}, f)
            leak_path = os.path.join(folder, "noleak.npz")
            s_leak = dataset.build([SAMPLE], leak_path, exclude_eval_jsons=[eval_json])
            self.assertGreaterEqual(s_leak["rejected_games"].get("eval_d4_leak", 0), 1)
            self.assertLess(s_leak["games"], s_full["games"])


if __name__ == "__main__":
    unittest.main()
