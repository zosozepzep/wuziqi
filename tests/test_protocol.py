"""End-to-end checks using only Python's standard library."""
import re
import subprocess
import sys
import unittest

EXECUTABLE = sys.argv.pop(1)


def run_game(commands="", *options):
    return subprocess.run(
        [EXECUTABLE, "--mode", "protocol", "--depth", "2", "--time-ms", "0", *options],
        input=commands, capture_output=True, text=True, timeout=20,
    )


class ProtocolTests(unittest.TestCase):
    def test_bench_is_deterministic(self):
        runs = [subprocess.run([EXECUTABLE, "--mode", "bench", "--depth", "4"], capture_output=True, text=True, timeout=60)
                for _ in range(2)]
        for run_ in runs:
            self.assertEqual(run_.returncode, 0, run_.stderr)
        lines = [r.stdout.splitlines() for r in runs]
        self.assertEqual(len(lines[0]), 4)
        for index, line in enumerate(lines[0][:3]):
            self.assertRegex(line, rf"^BENCH position={index + 1} depth=4 nodes=\d+ ms=\d+$")
        self.assertRegex(lines[0][-1], r"^BENCH total nodes=\d+ ms=\d+ nps=\d+$")
        nodes = [[re.search(r"nodes=(\d+)", line).group(1) for line in run_] for run_ in lines]
        self.assertEqual(nodes[0], nodes[1])
        self.assertGreater(int(nodes[0][-1]), 100)
    def test_network_evaluation_switch(self):
        bench = subprocess.run([EXECUTABLE, "--mode", "bench", "--depth", "4", "--eval", "nn"],
                               capture_output=True, text=True, timeout=60)
        self.assertEqual(bench.returncode, 0, bench.stderr)
        self.assertRegex(bench.stdout.splitlines()[-1], r"^BENCH total nodes=\d+ ms=\d+ nps=\d+$")
        classic = subprocess.run([EXECUTABLE, "--mode", "bench", "--depth", "4", "--eval", "classic"],
                                 capture_output=True, text=True, timeout=60)
        default = subprocess.run([EXECUTABLE, "--mode", "bench", "--depth", "4"],
                                 capture_output=True, text=True, timeout=60)
        nodes = lambda run_: re.findall(r"nodes=(\d+)", run_.stdout)
        self.assertEqual(nodes(classic), nodes(default))
        self.assertNotEqual(nodes(bench), nodes(default))
        bad = subprocess.run([EXECUTABLE, "--eval", "bogus"], capture_output=True, text=True, timeout=20)
        self.assertEqual(bad.returncode, 2)
        small = run_game("", "--mode", "selfplay", "--size", "9", "--eval", "nn")
        self.assertEqual(small.returncode, 0, small.stderr)
        played = run_game("play 8 8\ngenmove\nquit\n", "--eval", "nn", "--rules", "renju")
        self.assertEqual(played.returncode, 0, played.stderr)
        self.assertRegex(played.stdout, r"MOVE white \d+ \d+ ongoing")
    def test_analysis_stats_and_feature_switches(self):
        result = run_game("info\nstats\nplay 8 8\nanalyze\nstats\nstatus\nvcf\nstatus\nquit\n",
                          "--tt-mb", "0", "--ordering", "0", "--incremental", "0", "--vcf-depth", "0")
        self.assertEqual(result.returncode, 0, result.stderr)
        lines = result.stdout.splitlines()
        self.assertIn("version=0.7.1", lines[0])
        self.assertEqual(lines[1], "ERROR no_search")
        self.assertTrue(lines[3].startswith("BEST white "))
        self.assertTrue(lines[4].startswith("STATS "))
        self.assertIn("tt_bytes=0", lines[4])
        self.assertEqual(lines[5], "STATUS white ongoing 1")
        self.assertEqual(lines[6], "VCF disabled nodes=0 length=0")
        self.assertEqual(lines[7], lines[5])

    def test_command_flow_and_output_isolation(self):
        result = run_game("status\nplay 8 8\nplay 8 8\nstatus\ngenmove\nstatus\nundo\nshow\nnew\nstatus\nquit\n")
        self.assertEqual(result.returncode, 0, result.stderr)
        lines = result.stdout.splitlines()
        self.assertEqual(lines[:4], ["STATUS black ongoing 0", "OK black 8 8 ongoing",
                                     "ERROR illegal_move", "STATUS white ongoing 1"])
        self.assertRegex(lines[4], r"^MOVE white \d+ \d+ ongoing$")
        self.assertEqual(lines[5:8], ["STATUS black ongoing 2", "OK undo", "BOARD 15"])
        board = lines[8:23]
        self.assertEqual(len(board), 15)
        self.assertEqual("".join(board).count("X"), 1)
        self.assertEqual("".join(board).count("O"), 0)
        self.assertEqual(board[7][7], "X")
        self.assertEqual(lines[23:], ["END", "OK new", "STATUS black ongoing 0", "BYE"])
        self.assertNotIn("search", result.stdout)
        self.assertIn("search depth=", result.stderr)

    def test_bad_input_recovers(self):
        result = run_game("undo\nplay 0 1\nplay 1 16\nplay 1 x\nplay 1 2 extra\n" +
                          "a" * 1000 + "\nplay 1 1\nstatus\nquit")
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout.splitlines(), [
            "ERROR no_history", "ERROR invalid_coordinate", "ERROR invalid_coordinate",
            "ERROR invalid_coordinate", "ERROR unknown_command", "ERROR line_too_long",
            "OK black 1 1 ongoing", "STATUS white ongoing 1", "BYE"])

    def test_game_over_and_undo(self):
        commands = "".join(f"play 8 {col}\nplay 1 {col * 2}\n" for col in range(1, 5))
        commands += "play 8 5\ngenmove\nplay 15 15\nundo\nstatus\nplay 9 5\nquit\n"
        result = run_game(commands)
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout.splitlines()[-8:], [
            "OK white 1 8 ongoing", "OK black 8 5 black_win", "ERROR game_over",
            "ERROR game_over", "OK undo", "STATUS black ongoing 8",
            "OK black 9 5 ongoing", "BYE"])

    def test_ai_blocks_injected_position(self):
        commands = "".join(f"play 1 {col}\nplay 10 {col * 2}\n" for col in range(1, 4))
        commands += "play 1 4\ngenmove\nquit\n"
        result = run_game(commands, "--candidates", "1")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("MOVE white 1 5 ongoing", result.stdout)

    def test_node_and_time_budgets(self):
        result = run_game("play 8 8\ngenmove\nquit\n", "--nodes", "1")
        self.assertEqual(result.returncode, 0)
        self.assertRegex(result.stdout, r"MOVE white \d+ \d+ ongoing")
        self.assertIn("depth=0 nodes=1", result.stderr)
        self.assertIn("stop=nodes", result.stderr)
        result = run_game("play 8 8\ngenmove\nquit\n", "--depth", "12", "--time-ms", "50")
        self.assertEqual(result.returncode, 0)
        self.assertIn("stop=time", result.stderr)
        elapsed = int(re.search(r"elapsed_ms=(\d+)", result.stderr).group(1))
        self.assertLess(elapsed, 1500)  # Allow coarse Windows timer/scheduler granularity.

    def test_selfplay_completes(self):
        for rules in ["freestyle", "exact-five"]:
            result = run_game("", "--mode", "selfplay", "--size", "5", "--nodes", "100",
                              "--rules", rules)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertRegex(result.stdout, r"RESULT (black_win|white_win|draw) moves=\d+")
            moves = re.findall(r"^AI (black|white): (\d+) (\d+)$", result.stdout, re.MULTILINE)
            self.assertLessEqual(len(moves), 25)
            self.assertEqual(len({(row, col) for _, row, col in moves}), len(moves))
            for index, (side, row, col) in enumerate(moves):
                self.assertEqual(side, "black" if index % 2 == 0 else "white")
                self.assertTrue(1 <= int(row) <= 5 and 1 <= int(col) <= 5)

    def test_human_modes(self):
        result = run_game("8 8\nundo\nquit\n", "--mode", "human", "--nodes", "100")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("You are black", result.stdout)
        self.assertIn("AI white:", result.stdout)
        result = run_game("quit\n", "--mode", "human", "--human", "white", "--nodes", "100")
        self.assertEqual(result.returncode, 0)
        self.assertIn("AI black: 8 8", result.stdout)

    def test_reject_invalid_options(self):
        for options in [("--size", "20"), ("--depth", "0"), ("--nodes", "-1"),
                        ("--time-ms", "18446744073709551616"), ("--rules", "bogus-rule"),
                        ("--mode", "bad"), ("--size",), ("--tt-mb", "1025"),
                        ("--ordering", "2"), ("--vcf-depth", "13"), ("--vcf-nodes", "-1"), ("--vct-depth", "13"), ("--vct-nodes", "0"), ("--fast-threats", "2")]:
            result = run_game("", *options)
            self.assertEqual(result.returncode, 2, options)
            self.assertEqual(result.stdout, "")


if __name__ == "__main__":
    unittest.main()
