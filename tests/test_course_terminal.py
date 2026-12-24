"""Course terminal UI and protocol boundary regressions."""
import os
import re
import subprocess
import sys
import tempfile
import unittest

EXECUTABLE = sys.argv.pop(1)


def run(commands, *options):
    return subprocess.run([EXECUTABLE, "--mode", "course", "--time-ms", "30",
                           "--depth", "3", *options], input=commands,
                          capture_output=True, text=True, timeout=20)


class CourseTerminalTests(unittest.TestCase):
    def test_course_vcf_is_opt_in(self):
        result = run("vcf\nquit\n", "--mode", "protocol", "--rules", "renju")
        self.assertIn("VCF disabled nodes=0 length=0", result.stdout)
        enabled = run("vcf\nquit\n", "--mode", "protocol", "--rules", "renju", "--vcf-depth", "1")
        self.assertNotIn("VCF disabled", enabled.stdout)
        self.assertNotIn("VCF unsupported", enabled.stdout)

    def test_course_mode_plays_with_the_network_by_default(self):
        self.assertIn("Evaluation: network", run("quit\n").stdout)
        self.assertIn("Evaluation: classic", run("quit\n", "--eval", "classic").stdout)
        self.assertNotIn("Evaluation:", run("quit\n", "--mode", "pvp").stdout)
        version = subprocess.run([EXECUTABLE, "--version"], capture_output=True, text=True, timeout=20)
        self.assertEqual(version.stdout.strip(), "gomoku 0.7.1")

    def test_three_second_profile(self):
        for value in ("0", "2801", "3000", "15000"):
            self.assertEqual(run("quit\n", "--time-ms", value).returncode, 2, value)
        self.assertEqual(run("quit\n", "--time-ms", "2800").returncode, 0)
        default = subprocess.run([EXECUTABLE, "--mode", "course", "--help"], capture_output=True, text=True)
        self.assertIn("course default: 2500", default.stdout)
        self.assertIn("3000 ms forfeit", default.stdout)

    def test_course_default_depth_uses_the_time_budget(self):
        # Without --depth the search must not stop at a shallow fixed depth
        # and leave most of the per-move budget unused (use an off-book move A1).
        result = subprocess.run([EXECUTABLE, "--mode", "course", "--time-ms", "2000", "--stats", "1"],
                                input="H8\nA1\nquit\n",
                                capture_output=True, text=True, timeout=20)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("stop=time", result.stderr)
        self.assertNotIn("stop=depth", result.stderr)
        self.assertIn("course default: 32", subprocess.run([EXECUTABLE, "--help"], capture_output=True, text=True).stdout)

    def test_search_statistics_are_hidden_unless_asked_for(self):
        # Moves are relayed by hand at the tournament: the screen shows the move and the time, nothing else.
        quiet = run("H8\nquit\n")
        self.assertEqual(quiet.returncode, 0, quiet.stderr)
        self.assertEqual(quiet.stderr, "")
        self.assertRegex(quiet.stdout, r"AI white: [A-O]\d+\nThinking: ")
        self.assertIn("search depth=", run("H8\nquit\n", "--stats", "1").stderr)
        self.assertEqual(run("H8\nquit\n", "--stats", "0").stderr, "")
        self.assertEqual(run("quit\n", "--stats", "2").returncode, 2)
        # Other modes keep printing them by default.
        self.assertIn("search depth=", run("play 8 8\ngenmove\nquit\n", "--mode", "protocol").stderr)
        self.assertEqual(run("play 8 8\ngenmove\nquit\n", "--mode", "protocol", "--stats", "0").stderr, "")

    def test_max_time_is_reported(self):
        result = run("quit\n", "--human", "white")
        self.assertRegex(result.stdout,
            r"Thinking: \d+\.\d{2} s \| Average: \d+\.\d{2} s \| Max: \d+\.\d{2} s \| AI moves: 1")

    def last_score(self, result):
        return re.findall(r"Match: You (\d+) - (\d+) AI", result.stdout)[-1]

    def test_swap_and_match_score(self):
        # Human (black) resigns game 1, swap, AI plays black in game 2.
        result = run("H8\nresign\nswap\nquit\n")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.last_score(result), ("0", "1"))
        self.assertIn("You are white.", result.stdout)
        self.assertIn("AI black: H8", result.stdout)
        # A second resignation, now with the human holding white, is credited to the AI again.
        again = run("H8\nresign\nswap\nresign\nnew\nquit\n")
        self.assertEqual(self.last_score(again), ("0", "2"))

    def test_swap_mid_game_does_not_score(self):
        result = run("H8\nswap\nquit\n")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.last_score(result), ("0", "0"))
        self.assertIn("You are white.", result.stdout)

    def test_undo_after_game_over_retracts_score(self):
        result = run("H8\nresign\nundo\nswap\nquit\n")
        scores = re.findall(r"Match: You (\d+) - (\d+) AI", result.stdout)
        self.assertIn(("0", "1"), scores)
        self.assertEqual(scores[-1], ("0", "0"))

    def test_two_player_match_score(self):
        result = run("H8\nresign\nswap\nH8\nresign\nnew\nquit\n", "--mode", "pvp")
        self.assertEqual(result.returncode, 0, result.stderr)
        # Game 1: white (B) to move resigns -> A scores. Game 2: A now holds white and resigns -> B scores.
        self.assertEqual(re.findall(r"Match: A (\d+) - (\d+) B", result.stdout)[-1], ("1", "1"))

    def test_coordinate_orientation_and_last_move(self):
        result = run("A1\np15\nH+8\nH8 extra\nh8\no15\nquit\n", "--mode", "pvp")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("Illegal placement", result.stdout)
        self.assertIn("Invalid coordinate", result.stdout)
        self.assertIn("Expected one coordinate", result.stdout)
        self.assertIn("Last move: black H8", result.stdout)
        self.assertIn("Last move: white O15", result.stdout)
        rows = re.findall(r"^\s*(\d+) ([+XOxo-]+)$", result.stdout, re.MULTILINE)[-15:]
        self.assertEqual([int(row) for row, _ in rows], list(range(15, 0, -1)))
        self.assertEqual(rows[0][1].split("--")[14], "o")
        self.assertEqual(rows[7][1].split("--")[7], "X")
        self.assertIn("A  B  C  D  E  F  G  H  I  J  K  L  M  N  O", result.stdout)

    def test_ai_sides_and_timing_reset(self):
        result = run("quit\n", "--human", "white")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("AI black: H8", result.stdout)
        self.assertRegex(result.stdout, r"Thinking: \d+\.\d{2} s \| Average: \d+\.\d{2} s \| Max: \d+\.\d{2} s \| AI moves: 1")
        result = run("H8\nnew\nH8\nundo\nH8\nquit\n")
        self.assertEqual(result.returncode, 0, result.stderr)
        times = re.findall(r"Thinking: (\d+\.\d{2}) s \| Average: (\d+\.\d{2}) s \| Max: (\d+\.\d{2}) s \| AI moves: (\d+)", result.stdout)
        self.assertEqual(len(times), 3)
        for duration, average, longest, count in times:
            self.assertEqual(duration, average)
            self.assertEqual(duration, longest)
            self.assertEqual(count, "1")

    def test_foul_loss_undo_and_restart(self):
        moves = "G8\nA1\nI8\nC1\nH7\nE1\nH9\nG1\nH8\n"
        result = run(moves + "A2\nundo\nnew\nA1\nquit\n", "--mode", "pvp", "--center-first", "0")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("Forbidden move. Black loses.", result.stdout)
        self.assertIn("RESULT white_win moves=9", result.stdout)
        self.assertIn("Game over. Enter new, undo, or quit.", result.stdout)
        self.assertTrue(result.stdout.rstrip().endswith("white >"))
        self.assertIn("Last move: black A1", result.stdout)

    def test_white_opening_and_resign(self):
        result = run("H8\nH7\nI8\nH9\nresign\nnew\nquit\n", "--mode", "pvp", "--white-opening", "upper")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.count("Illegal placement"), 2)
        self.assertIn("Last move: white H9", result.stdout)
        self.assertIn("black resigns.", result.stdout)
        self.assertIn("RESULT white_win moves=2", result.stdout)
        self.assertTrue(result.stdout.rstrip().endswith("black >"))

    def test_protocol_keeps_numeric_coordinates_and_adjudicates_foul(self):
        commands = "play 8 7\nplay 1 1\nplay 8 9\nplay 1 3\nplay 7 8\nplay 1 5\nplay 9 8\nplay 1 7\nplay 8 8\n"
        result = run(commands + "vcf\nanalyze\ngenmove\nundo\nstatus\nquit\n", "--mode", "protocol",
                     "--rules", "renju", "--center-first", "0")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.splitlines()[-7:], ["OK black 8 8 white_win", "ERROR game_over",
                         "ERROR game_over", "ERROR game_over", "OK undo", "STATUS black ongoing 8", "BYE"])

    def test_invalid_profile_options(self):
        for options in [("--size", "13"), ("--time-ms", "0"), ("--time-ms", "15000"),
                        ("--white-opening", "bad"), ("--center-first", "2"),
                        ("--rules", "freestyle", "--center-first", "1")]:
            result = run("quit\n", *options)
            self.assertEqual(result.returncode, 2, options)
            self.assertEqual(result.stdout, "")

    def test_save_load_and_replay_workflow(self):
        with tempfile.TemporaryDirectory() as tmpdir:
            record_path = os.path.join(tmpdir, "sample.gmk")
            # Play a 5-move sequence in pvp, save, replay current game, and verify exit preserves board.
            cmds = (
                f"H8\nI9\nH9\nI8\nH10\nsave {record_path}\n"
                "replay\nnext\nnext\nlist\ngoto 5\nprev\nstart\nend\nexit\nquit\n"
            )
            result = run(cmds, "--mode", "pvp")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn(f"Saved 5 move(s) to {record_path}.", result.stdout)
            self.assertIn("Entering replay (current game, 5 move(s)).", result.stdout)
            self.assertIn("Replay: step 2/5 | status=ongoing", result.stdout)
            self.assertIn("*2.W:I9", result.stdout)
            self.assertIn("Replay: step 5/5 | status=ongoing", result.stdout)
            self.assertIn("Replay: step 4/5 | status=ongoing", result.stdout)
            self.assertIn("Exited replay.", result.stdout)
            self.assertTrue(os.path.exists(record_path))

            # Load saved record into a fresh pvp session, continue playing, and replay from file directly.
            cmds2 = (
                f"load {record_path}\nI10\n"
                f"replay {record_path}\nend\nq\nquit\n"
            )
            result2 = run(cmds2, "--mode", "pvp")
            self.assertEqual(result2.returncode, 0, result2.stderr)
            self.assertIn(f"Loaded 5 move(s) from {record_path}.", result2.stdout)
            self.assertIn("Last move: white I10", result2.stdout)
            self.assertIn(f"Entering replay ({record_path}, 5 move(s)).", result2.stdout)
            self.assertIn("Last move: black H10", result2.stdout)

    def test_save_and_replay_after_foul_end_and_error_handling(self):
        with tempfile.TemporaryDirectory() as tmpdir:
            foul_path = os.path.join(tmpdir, "foul.gmk")
            bad_path = os.path.join(tmpdir, "bad.gmk")
            with open(bad_path, "w", encoding="utf-8") as fh:
                fh.write("GOMOKU_RECORD 1\nSIZE 15\nRULES renju\nRESULT ongoing\nMOVES 1\nZ99\n")
            moves = "G8\nA1\nI8\nC1\nH7\nE1\nH9\nG1\nH8\n"
            result = run(moves + f"save {foul_path}\nreplay\nend\nq\nload {bad_path}\nquit\n",
                         "--mode", "pvp", "--center-first", "0")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("Forbidden move. Black loses.", result.stdout)
            self.assertIn(f"Saved 9 move(s) to {foul_path}.", result.stdout)
            self.assertIn("Replay: step 9/9 | status=white_win", result.stdout)
            self.assertIn("Invalid move coordinate at step 1", result.stdout)


if __name__ == "__main__":
    unittest.main()
