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
            n_b, _ = repair_book.extract_loss_decision_positions(
                [gp], max_ply=20, excluded_fams=set(), side_filter="black"
            )
            self.assertEqual(n_b, 0)

    def test_renju26_roots_protected_from_dev_json_diagonal(self):
        dev_json = ROOT / "data/openings/dev.json"
        if dev_json.exists():
            fams, keys = repair_book.load_eval_exclusion_sets([dev_json], protect_renju26=True)
            # H8=(7,7), I7=(6,8), G7=(6,6) is indirect-07 (diagonal in dev.json)
            k_ind07, _ = canonical_key_and_t([(7, 7), (6, 8), (6, 6)])
            self.assertNotIn(k_ind07, keys)

    def test_extract_proactive_white_traps(self):
        r26_path = ROOT / "data/openings/renju-26.json"
        if not r26_path.exists():
            return
        from training.build_book import d4_apply
        r26 = json.loads(r26_path.read_text(encoding="utf-8"))["openings"]
        m0 = [tuple(m) for m in r26[0]["moves"]]
        k3, t3 = canonical_key_and_t(m0)
        w4 = (6, 6) if (6, 6) not in m0 else (8, 8)
        cr4, cc4 = d4_apply(t3, *w4)
        m4 = m0 + [w4]
        k4, t4 = canonical_key_and_t(m4)
        b5 = (5, 5) if (5, 5) not in m4 else (9, 9)
        cr5, cc5 = d4_apply(t4, *b5)
        m5 = m4 + [b5]
        k5, t5 = canonical_key_and_t(m5)
        w6 = (4, 4) if (4, 4) not in m5 else (10, 10)
        cr6, cc6 = d4_apply(t5, *w6)
        entries = {
            k3: (k3, cr4, cc4, 0, 3, -50),
            k4: (k4, cr5, cc5, 0, 4, 80),
            k5: (k5, cr6, cc6, 0, 5, -600),
        }
        traps = repair_book.extract_proactive_white_traps(entries, max_ply=20, excluded_fams=set(), trap_eval=-450)
        self.assertEqual(len(traps), 1)
        self.assertEqual(traps[0]["side"], "white")
        self.assertEqual([d["ply"] for d in traps[0]["decisions"]], [3, 5])

    def test_merge_winning_paths_priority_and_lock(self):
        with tempfile.TemporaryDirectory() as td:
            td = Path(td)
            mvs = [(7, 7), (6, 7), (5, 6), (6, 6), (7, 6), (8, 6)]
            k3, _ = canonical_key_and_t(mvs[:3])
            k5, _ = canonical_key_and_t(mvs[:5])
            b1 = td / "b1.gbook"
            b2 = td / "b2.gbook"
            build_asym_book.write_gbook({k3: (k3, 6, 6, 0, 3, -50), k5: (k5, 8, 6, 0, 5, -20)}, b1, 20)
            build_asym_book.write_gbook({k3: (k3, 7, 8, 0, 3, -10), k5: (k5, 8, 8, 0, 5, 10)}, b2, 20)
            g1 = td / "g1.jsonl"
            g2 = td / "g2.jsonl"
            rec_w = {"result": "a_win", "black": "b", "opening_id": "op1",
                     "moves": [{"row": r, "col": c} for r, c in mvs]}
            rec_l = {"result": "b_win", "black": "b", "opening_id": "op1",
                     "moves": [{"row": r, "col": c} for r, c in mvs]}
            g1.write_text(json.dumps(rec_l) + "\n", encoding="utf-8")
            g2.write_text(json.dumps(rec_w) + "\n", encoding="utf-8")
            entries = {k3: (k3, 1, 1, 0, 3, -999)}
            locked, won, copied, conf = repair_book.merge_winning_paths(
                entries, [(b1, g1), (b2, g2)], max_ply=20, excluded_keys=set()
            )
            self.assertEqual(conf, 0)
            self.assertEqual(won, {("op1", "white"): 1})
            self.assertEqual(locked, {k3, k5})
            self.assertEqual((entries[k3][1], entries[k3][2]), (7, 8))
            self.assertGreaterEqual(copied, 2)


if __name__ == "__main__":
    unittest.main()
