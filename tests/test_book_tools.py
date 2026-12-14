"""Unit tests for Route B book repair, Drop-out Expansion, and GBK1 zero-leakage guards."""
import json
import os
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "tools"))

from training import build_asym_book, repair_book
from training.build_book import canonical_key_and_t


class BookToolsTest(unittest.TestCase):
    def test_gbook_roundtrip_and_purge(self):
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "test.gbook"
            k_leg, _ = canonical_key_and_t([(7, 7), (7, 8), (8, 8)])
            k_eval, _ = canonical_key_and_t([(7, 7), (6, 6), (8, 7)])
            k_good, _ = canonical_key_and_t([(7, 7), (6, 7), (8, 6)])
            entries = {
                k_leg: (k_leg, 7, 6, 0, 0, 0),
                k_eval: (k_eval, 5, 5, 0, 3, 50),
                k_good: (k_good, 7, 8, 1, 3, 30000),
            }
            cnt, nbytes = build_asym_book.write_gbook(entries, p, max_ply=20)
            self.assertEqual(cnt, 3)
            self.assertEqual(nbytes, 24 + 3 * 16)
            loaded = build_asym_book.load_gbook(p)
            self.assertEqual(loaded, entries)

            cleaned, rem_eval, rem_leg = repair_book.purge_excluded_and_legacy(
                loaded, excluded_keys={k_eval}, drop_legacy_ply0=True
            )
            self.assertEqual(rem_eval, 1)
            self.assertEqual(rem_leg, 1)
            self.assertEqual(list(cleaned.keys()), [k_good])

    def test_overwrite_policy_repairs_traps_and_preserves_proven_win(self):
        # Negative trap overwritten by better move
        old_trap = (123, 7, 7, 0, 11, -350)
        self.assertTrue(repair_book.should_overwrite_entry(old_trap, (8, 8), -20, 0))
        # Proven win never overwritten by non-proven move
        old_win = (123, 7, 7, 1, 11, 30000)
        self.assertFalse(repair_book.should_overwrite_entry(old_win, (8, 8), 500, 0))
        # Newly discovered proven win always overwrites non-proven move
        old_normal = (123, 7, 7, 0, 11, 400)
        self.assertTrue(repair_book.should_overwrite_entry(old_normal, (9, 9), 30000, 1))

    def test_dropout_cost_ordering(self):
        c_main = build_asym_book.dropout_child_cost(0.0, reply_rank=0, parent_abs_eval=50, ply=6, our_parity=1)
        c_side = build_asym_book.dropout_child_cost(0.0, reply_rank=3, parent_abs_eval=50, ply=6, our_parity=1)
        c_lopsided = build_asym_book.dropout_child_cost(0.0, reply_rank=0, parent_abs_eval=600, ply=6, our_parity=1)
        self.assertLess(c_main, c_side)
        self.assertLess(c_main, c_lopsided)

    def test_extract_loss_decision_positions(self):
        with tempfile.TemporaryDirectory() as td:
            gp = Path(td) / "games.jsonl"
            moves = [
                {"row": 7, "col": 7}, {"row": 6, "col": 7}, {"row": 5, "col": 6},
                {"row": 6, "col": 6}, {"row": 7, "col": 6}, {"row": 8, "col": 6},
            ]
            rec_loss = {"result": "b_win", "black": "b", "opening_id": "op-test", "moves": moves}
            rec_win = {"result": "a_win", "black": "a", "opening_id": "op-win", "moves": moves}
            gp.write_text(json.dumps(rec_loss) + "\n" + json.dumps(rec_win) + "\n", encoding="utf-8")
            n_loss, items = repair_book.extract_loss_decision_positions([gp], max_ply=20, excluded_fams=set())
            self.assertEqual(n_loss, 1)
            # Our side is white (odd plies >= 3): ply 3 (len 3) and ply 5 (len 5)
            plies = sorted(len(x[2]) for x in items)
            self.assertEqual(plies, [3, 5])


if __name__ == "__main__":
    unittest.main()
