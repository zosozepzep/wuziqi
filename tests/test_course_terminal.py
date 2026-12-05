"""Historical course UI and protocol boundary regressions."""
import re
import subprocess
import sys
import unittest

EXECUTABLE = sys.argv.pop(1)


def run(commands, *options):
    return subprocess.run([EXECUTABLE, "--mode", "course", "--time-ms", "30",
                           "--depth", "3", *options], input=commands,
                          capture_output=True, text=True, timeout=20)


class CourseTerminalTests(unittest.TestCase):
    def test_course_vcf_is_opt_in(self):
        result = run("vcf\nquit\n", "--mode", "protocol", "--rules", "course2025")
        self.assertIn("VCF disabled nodes=0 length=0", result.stdout)
        enabled = run("vcf\nquit\n", "--mode", "protocol", "--rules", "course2025", "--vcf-depth", "1")
        self.assertNotIn("VCF disabled", enabled.stdout)
        self.assertNotIn("VCF unsupported", enabled.stdout)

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
        self.assertRegex(result.stdout, r"Thinking: \d+\.\d{2} s \| Average: \d+\.\d{2} s \| AI moves: 1")
        result = run("H8\nnew\nH8\nundo\nH8\nquit\n")
        self.assertEqual(result.returncode, 0, result.stderr)
        times = re.findall(r"Thinking: (\d+\.\d{2}) s \| Average: (\d+\.\d{2}) s \| AI moves: (\d+)", result.stdout)
        self.assertEqual(len(times), 3)
        for duration, average, count in times:
            self.assertEqual(duration, average)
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
                     "--rules", "course2025", "--center-first", "0")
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


if __name__ == "__main__":
    unittest.main()
