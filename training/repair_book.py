"""Targeted Book Learning & backtracking repair for GBK1 opening books.

Scans real match logs (games.jsonl), locates every loss, and re-evaluates our
decision plies up to --max-ply using high-node AVX-512 VNNI Rapfi (e.g. 250k nodes).
When high-node analysis finds a better line (or repairs a losing / negative-eval trap),
it overwrites the old book entry and expands opponent Top-K counter-replies along
the repaired line (and early book-exit nodes) so the book holds deep into the midgame.

Enforces zero D4 family leakage against all non-renju-26 evaluation JSONs.
"""
import argparse
import json
import sys
import time
from pathlib import Path

import torch

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "tools"))
from game_record import Position  # noqa: E402
from generate_openings import family  # noqa: E402
from training.build_asym_book import (  # noqa: E402
    FLAG_PROVEN_WIN,
    eval_batch_rapfi,
    gpu_topk_replies,
    load_gbook,
    write_gbook,
)
from training.build_book import COURSE, canonical_key_and_t, d4_apply, d4_inv  # noqa: E402
from training.model import LineNet  # noqa: E402


def load_eval_exclusion_sets(json_paths):
    """Return (excluded_d4_families, excluded_canonical_keys) for all len>=2 openings."""
    fams = set()
    keys = set()
    for p in json_paths:
        path = Path(p)
        if not path.exists():
            continue
        obj = json.loads(path.read_text(encoding="utf-8"))
        for o in obj.get("openings", []):
            moves = [tuple(m) for m in o["moves"]]
            if len(moves) >= 2:
                fams.add(family(moves, 15))
                k, _ = canonical_key_and_t(moves)
                keys.add(k)
    return fams, keys


def purge_excluded_and_legacy(entries, excluded_keys, drop_legacy_ply0=True):
    """Remove any eval-overlapping keys and optionally legacy ply=0 C-book remnants."""
    removed_eval = 0
    removed_legacy = 0
    cleaned = {}
    for k, entry in entries.items():
        if k in excluded_keys:
            removed_eval += 1
            continue
        if drop_legacy_ply0 and entry[4] == 0:
            removed_legacy += 1
            continue
        cleaned[k] = entry
    return cleaned, removed_eval, removed_legacy


def extract_loss_decision_positions(game_paths, max_ply, excluded_fams):
    """Collect our decision prefixes from every lost game (up to max_ply) in reverse order."""
    items = []
    seen = set()
    loss_count = 0
    for gp in game_paths:
        p = Path(gp)
        if not p.exists():
            continue
        for line in p.read_text(encoding="utf-8").splitlines():
            if not line.strip():
                continue
            g = json.loads(line)
            if g.get("result") != "b_win":
                continue
            loss_count += 1
            our_is_black = (g.get("black") == "a")
            moves = [(m["row"], m["col"]) for m in g["moves"]]
            limit = min(len(moves), max_ply)
            # Walk backward from deep decision ply toward ply 3 so backtracking covers traps cleanly
            for ply in range(limit - 1, 2, -1):
                is_our_turn = (ply % 2 == 0) if our_is_black else (ply % 2 == 1)
                if not is_our_turn:
                    continue
                prefix = moves[:ply]
                if family(prefix, 15) in excluded_fams:
                    continue
                pos = Position(15, "course2025", COURSE)
                ok = True
                for r, c in prefix:
                    if pos.result != "ongoing" or not pos.is_legal(r, c):
                        ok = False
                        break
                    pos.play(r, c)
                if not ok or pos.result != "ongoing":
                    continue
                k, t = canonical_key_and_t(prefix)
                if k not in seen:
                    seen.add(k)
                    items.append((k, t, prefix, g.get("opening_id", "?")))
    return loss_count, items


def should_overwrite_entry(old_entry, new_mv_canon, new_ev, new_flags, min_gain=35):
    """Decide whether a high-node Rapfi re-evaluation should overwrite an existing book entry."""
    if old_entry is None:
        return True
    _, old_r, old_c, old_flags, old_ply, old_ev = old_entry
    if old_ply == 0:
        return True
    # Always adopt a newly discovered proven win
    if (new_flags & FLAG_PROVEN_WIN) and not (old_flags & FLAG_PROVEN_WIN):
        return True
    # Never overwrite a proven win with a non-proven move
    if (old_flags & FLAG_PROVEN_WIN) and not (new_flags & FLAG_PROVEN_WIN):
        return False
    # If high-node Rapfi recommends a different move, overwrite when eval improves or old line was losing/negative
    if (old_r, old_c) != new_mv_canon:
        if old_ev <= -150 or new_ev >= old_ev + min_gain:
            return True
        # Even for equal evals, high-node move on a lost game line is strictly preferred unless clearly worse
        return new_ev >= old_ev - 20
    # Same move: refresh eval & flags to high-node ground truth
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--in-book", required=True, help="existing GBK1 book to repair")
    parser.add_argument("--out", required=True, help="output repaired GBK1 book path")
    parser.add_argument("--games", nargs="+", required=True, help="games.jsonl files to scan for losses")
    parser.add_argument("--nodes", type=int, default=250000, help="high-node Rapfi budget for backtracking repair")
    parser.add_argument("--extend-nodes", type=int, default=120000, help="Rapfi budget for repaired counter-lines")
    parser.add_argument("--and-nodes", type=int, default=24000, help="Rapfi budget for opponent AND-node replies")
    parser.add_argument("--procs", type=int, default=12)
    parser.add_argument("--max-ply", type=int, default=24)
    parser.add_argument("--extend-rounds", type=int, default=3,
                        help="number of AND->OR extension rounds (each round adds +2 plies)")
    parser.add_argument("--extend-width", type=int, default=3,
                        help="number of opponent replies expanded per repaired line")
    parser.add_argument("--model-pt", default=str(ROOT / "training/runs/mix192-p4-stage20/model.pt"))
    parser.add_argument("--model-hidden", type=int, default=1024)
    parser.add_argument("--drop-legacy-ply0", action="store_true", default=True)
    parser.add_argument("--keep-legacy-ply0", action="store_false", dest="drop_legacy_ply0")
    parser.add_argument("--exclude", type=Path, action="append", default=[])
    parser.add_argument("--engine", default=str(ROOT / "enemy/rapfi/pbrain-rapfi-windows-avx512vnni.exe"))
    args = parser.parse_args()

    exclude_paths = list(args.exclude)
    if not exclude_paths:
        exclude_paths = [p for p in sorted((ROOT / "data/openings").glob("*.json")) if p.name != "renju-26.json"]
    excluded_fams, excluded_keys = load_eval_exclusion_sets(exclude_paths)

    t0 = time.time()
    entries = load_gbook(args.in_book)
    entries, rem_eval, rem_leg = purge_excluded_and_legacy(entries, excluded_keys, args.drop_legacy_ply0)
    print(f"[repair] loaded {args.in_book}: kept={len(entries):,} (purged eval={rem_eval}, legacy_ply0={rem_leg})",
          flush=True)

    loss_count, decision_items = extract_loss_decision_positions(args.games, args.max_ply, excluded_fams)
    print(f"[repair] scanned {loss_count} losses -> {len(decision_items)} unique decision positions (<= ply {args.max_ply})",
          flush=True)
    if not decision_items:
        count, nbytes = write_gbook(entries, args.out, args.max_ply)
        print(json.dumps({"entries": count, "bytes": nbytes, "repaired": 0, "added": 0}), flush=True)
        return

    engine = Path(args.engine).resolve()
    batch = [(k, t, moves) for k, t, moves, _ in decision_items]
    re_eval = eval_batch_rapfi(engine, args.nodes, args.procs, batch, tag="repair-hi")

    overwritten = 0
    added = 0
    and_frontier = []
    seen_and = set()

    for k, t, moves, op_id in decision_items:
        if k not in re_eval:
            continue
        cr, cc, ev, flags, _, mv = re_eval[k]
        old = entries.get(k)
        if should_overwrite_entry(old, (cr, cc), ev, flags):
            changed_move = old is None or (old[1], old[2]) != (cr, cc)
            if old is None:
                added += 1
            elif changed_move:
                overwritten += 1
                print(f"[repair] OVERWRITE {op_id} ply={len(moves)+1}: "
                      f"old_ev={old[5]} -> new_ev={ev} flags={flags}", flush=True)
            entries[k] = (k, cr, cc, flags, len(moves), ev)
            if not (flags & FLAG_PROVEN_WIN) and len(moves) + 1 < args.max_ply:
                child_and = moves + [mv]
                pos = Position(15, "course2025", COURSE)
                ok = True
                for r, c in child_and:
                    if pos.result != "ongoing" or not pos.is_legal(r, c):
                        ok = False
                        break
                    pos.play(r, c)
                if ok and pos.result == "ongoing":
                    ak, _ = canonical_key_and_t(child_and)
                    if ak not in seen_and:
                        seen_and.add(ak)
                        and_frontier.append(child_and)

    print(f"[repair] high-node pass done: overwritten={overwritten}, added={added}, "
          f"extension_roots={len(and_frontier)}", flush=True)

    # Extend repaired & early-exit lines against strong opponent replies (Rapfi #1 + GPU policy Top-K)
    if and_frontier and args.extend_rounds > 0:
        device = "cuda" if torch.cuda.is_available() else "cpu"
        model = LineNet(hidden=args.model_hidden).to(device)
        model.load_state_dict(torch.load(args.model_pt, map_location=device, weights_only=True))
        model.eval()
        model.fake_quant = True

        for r_idx in range(1, args.extend_rounds + 1):
            if not and_frontier:
                break
            gpu_cands = gpu_topk_replies(model, device, and_frontier, lambda _p: args.extend_width)
            and_items = []
            for mvs in and_frontier:
                ak, at = canonical_key_and_t(mvs)
                and_items.append((ak, at, mvs))
            and_res = eval_batch_rapfi(engine, args.and_nodes, args.procs, and_items, tag=f"ext{r_idx}-and")

            next_or = []
            seen_or = set()
            for mvs, cands in zip(and_frontier, gpu_cands):
                ak, _ = canonical_key_and_t(mvs)
                merged = []
                if ak in and_res:
                    merged.append(and_res[ak][5])
                for c in cands:
                    if c not in merged:
                        merged.append(c)
                    if len(merged) >= args.extend_width:
                        break
                for reply in merged:
                    child = mvs + [reply]
                    if len(child) > args.max_ply or family(child, 15) in excluded_fams:
                        continue
                    pos = Position(15, "course2025", COURSE)
                    ok = True
                    for r, c in child:
                        if pos.result != "ongoing" or not pos.is_legal(r, c):
                            ok = False
                            break
                        pos.play(r, c)
                    if not ok or pos.result != "ongoing":
                        continue
                    ck, ct = canonical_key_and_t(child)
                    if ck not in seen_or and ck not in excluded_keys:
                        seen_or.add(ck)
                        next_or.append((ck, ct, child))

            if not next_or:
                break
            or_res = eval_batch_rapfi(engine, args.extend_nodes, args.procs, next_or, tag=f"ext{r_idx}-or")
            next_and = []
            for ck, (cr, cc, ev, flags, mvs, mv) in or_res.items():
                old = entries.get(ck)
                if should_overwrite_entry(old, (cr, cc), ev, flags):
                    if old is None:
                        added += 1
                    entries[ck] = (ck, cr, cc, flags, len(mvs), ev)
                if not (flags & FLAG_PROVEN_WIN) and len(mvs) + 1 < args.max_ply:
                    cand_and = mvs + [mv]
                    pos = Position(15, "course2025", COURSE)
                    ok = True
                    for r, c in cand_and:
                        if pos.result != "ongoing" or not pos.is_legal(r, c):
                            ok = False
                            break
                        pos.play(r, c)
                    if ok and pos.result == "ongoing":
                        ak, _ = canonical_key_and_t(cand_and)
                        if ak not in seen_and:
                            seen_and.add(ak)
                            next_and.append(cand_and)
            print(f"[repair] ext round {r_idx}: expanded {len(or_res)} OR nodes -> next_and={len(next_and)}", flush=True)
            and_frontier = next_and

    # Final strict zero-leakage assertion against all excluded eval JSONs
    leaks = sum(1 for k in entries if k in excluded_keys)
    if leaks > 0:
        raise RuntimeError(f"Zero-leakage assertion failed: {leaks} eval keys found in book!")

    max_ply_out = max([args.max_ply] + [e[4] for e in entries.values()])
    count, nbytes = write_gbook(entries, args.out, max_ply_out)
    dt = time.time() - t0
    print(json.dumps({
        "entries": count, "bytes": nbytes, "max_ply": max_ply_out,
        "overwritten": overwritten, "added": added, "eval_leaks": leaks,
        "seconds": round(dt, 1),
    }), flush=True)


if __name__ == "__main__":
    main()
