"""Targeted Refutation-Aware Book Learning & backtracking repair for GBK1 opening books.

Scans real match logs (games.jsonl), locates every loss (optionally filtered by --side),
and performs two-stage high-node repair:
  1. High-node re-evaluation of all decision prefixes along lost games (default 400k nodes).
  2. Refutation-aware minimax backtracking: walks backward from deep plies toward ply 3;
     whenever the move actually played in the lost game leads into a refuted/negative
     downstream position (<= --refute-threshold), evaluates top-K policy alternatives
     excluding the refuted move (300k nodes on child positions) and forces a switch to
     the strongest surviving escape line, backpropagating the improved score upward.
  3. Extends all repaired and early-exit lines against strong opponent Top-K replies.

Enforces zero D4 family leakage against all non-renju-26 evaluation JSONs while
protecting the 26 classic 3-ply renju-26 roots (e.g. indirect-07 vs dev.json diagonal).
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


def extract_proactive_white_traps(entries, max_ply, excluded_fams, trap_eval=-450):
    """Walk White mainlines (White book move -> Black book #1 reply) from all 26 classic openings
    and collect any mainline trajectory that dips to <= trap_eval (e.g. -500 or -30000)."""
    p = ROOT / "data/openings/renju-26.json"
    if not p.exists():
        return []
    r26 = json.loads(p.read_text(encoding="utf-8")).get("openings", [])
    traps = []
    for o in r26:
        mvs = [tuple(m) for m in o["moves"]]
        pos = Position(15, "course2025", COURSE)
        ok = True
        for r, c in mvs:
            if not pos.is_legal(r, c):
                ok = False
                break
            pos.play(r, c)
        if not ok or pos.result != "ongoing":
            continue
        decisions = []
        min_ev = 0
        while len(mvs) < max_ply and pos.result == "ongoing":
            k, t = canonical_key_and_t(mvs)
            e = entries.get(k)
            if e is None:
                break
            _, cr, cc, flags, _, ev = e
            mv = d4_inv(t, cr, cc)
            if not pos.is_legal(*mv):
                break
            if len(mvs) % 2 == 1:  # White's decision
                if ev < min_ev:
                    min_ev = ev
                if family(mvs, 15) not in excluded_fams:
                    decisions.append({
                        "key": k, "t": t, "ply": len(mvs),
                        "prefix": list(mvs), "played": mv,
                    })
            pos.play(*mv)
            mvs.append(mv)
        if min_ev <= trap_eval and decisions:
            traps.append({
                "opening_id": o["id"] + "#mainline",
                "side": "white",
                "total_plies": 30 if min_ev <= -20000 else 50,
                "decisions": decisions,
            })
    return traps


def load_renju26_roots():
    p = ROOT / "data/openings/renju-26.json"
    if not p.exists():
        return set(), set()
    ops = json.loads(p.read_text(encoding="utf-8")).get("openings", [])
    fams = {family([tuple(m) for m in o["moves"]], 15) for o in ops}
    keys = {canonical_key_and_t([tuple(m) for m in o["moves"]])[0] for o in ops}
    return fams, keys


def load_eval_exclusion_sets(json_paths, protect_renju26=True):
    """Return (excluded_d4_families, excluded_canonical_keys) for all len>=2 openings."""
    r26_fams, r26_keys = load_renju26_roots() if protect_renju26 else (set(), set())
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
                fam = family(moves, 15)
                k, _ = canonical_key_and_t(moves)
                if fam in r26_fams or k in r26_keys:
                    continue
                fams.add(fam)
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


def extract_lost_games(game_paths, max_ply, excluded_fams, side_filter="both"):
    """Return list of dicts for each lost game with ordered our-turn decision points."""
    lost_games = []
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
            our_is_black = (g.get("black") == "a")
            our_side = "black" if our_is_black else "white"
            if side_filter != "both" and our_side != side_filter:
                continue
            moves = [(m["row"], m["col"]) for m in g["moves"]]
            limit = min(len(moves), max_ply)
            decisions = []
            for ply in range(3, limit):
                if ((ply % 2 == 0) == our_is_black):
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
                    decisions.append({
                        "key": k,
                        "t": t,
                        "ply": ply,
                        "prefix": prefix,
                        "played": moves[ply],
                    })
            lost_games.append({
                "opening_id": g.get("opening_id", "?"),
                "side": our_side,
                "total_plies": len(moves),
                "decisions": decisions,
            })
    return lost_games


def extract_loss_decision_positions(game_paths, max_ply, excluded_fams, side_filter="both"):
    """Backward-compatible helper returning (loss_count, unique decision tuples)."""
    lost_games = extract_lost_games(game_paths, max_ply, excluded_fams, side_filter=side_filter)
    items = []
    seen = set()
    for lg in lost_games:
        for d in reversed(lg["decisions"]):
            if d["key"] not in seen:
                seen.add(d["key"])
                items.append((d["key"], d["t"], d["prefix"], lg["opening_id"]))
    return len(lost_games), items


def merge_winning_paths(entries, win_sources, max_ply, excluded_keys):
    """Merge and lock our-turn book entries along verified winning games in priority order.

    win_sources: list of (book_path, games_jsonl_path) in descending priority.
    For each (opening_id, side), takes the first source where we won (result == 'a_win'),
    copies every our-turn in-book entry along that winning trajectory (< max_ply) into
    `entries` (skipping excluded_keys), and adds those keys to `locked_keys`.
    """
    locked_keys = set()
    won_pairs = {}  # (opening_id, side) -> source_index
    conflicts = 0
    copied = 0
    for src_idx, (bp, gp) in enumerate(win_sources):
        gpath = Path(gp)
        if not gpath.exists():
            continue
        src_book = load_gbook(bp)
        for line in gpath.read_text(encoding="utf-8").splitlines():
            if not line.strip():
                continue
            g = json.loads(line)
            if g.get("result") != "a_win":
                continue
            op_id = g.get("opening_id", "?")
            our_is_black = (g.get("black") == "a")
            pair = (op_id, "black" if our_is_black else "white")
            if pair in won_pairs:
                continue
            won_pairs[pair] = src_idx
            mvs = [(m["row"], m["col"]) for m in g["moves"]]
            limit = min(len(mvs), max_ply)
            for ply in range(3, limit):
                if (ply % 2 == 0) != our_is_black:
                    continue
                k, _ = canonical_key_and_t(mvs[:ply])
                if k in excluded_keys:
                    continue
                e = src_book.get(k)
                if e is None or e[4] == 0:
                    continue
                if k in locked_keys:
                    cur = entries.get(k)
                    if cur is not None and (cur[1], cur[2]) != (e[1], e[2]):
                        conflicts += 1
                    continue
                if entries.get(k) != e:
                    copied += 1
                entries[k] = e
                locked_keys.add(k)
    return locked_keys, won_pairs, copied, conflicts


def should_overwrite_entry(old_entry, new_mv_canon, new_ev, new_flags, min_gain=35):
    """Decide whether a high-node Rapfi re-evaluation should overwrite an existing book entry."""
    if old_entry is None:
        return True
    _, old_r, old_c, old_flags, old_ply, old_ev = old_entry
    if old_ply == 0:
        return True
    if (new_flags & FLAG_PROVEN_WIN) and not (old_flags & FLAG_PROVEN_WIN):
        return True
    if (old_flags & FLAG_PROVEN_WIN) and not (new_flags & FLAG_PROVEN_WIN):
        return False
    if (old_r, old_c) != new_mv_canon:
        if old_ev <= -150 or new_ev >= old_ev + min_gain:
            return True
        return new_ev >= old_ev - 20
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--in-book", required=True, help="existing GBK1 book to repair")
    parser.add_argument("--out", required=True, help="output repaired GBK1 book path")
    parser.add_argument("--games", nargs="+", required=True, help="games.jsonl files to scan for losses")
    parser.add_argument("--side", choices=("both", "white", "black"), default="both",
                        help="filter losses by our color")
    parser.add_argument("--nodes", type=int, default=400000, help="high-node Rapfi budget for decision re-eval")
    parser.add_argument("--alt-nodes", type=int, default=300000, help="Rapfi budget for refutation-escape alternatives")
    parser.add_argument("--alt-width", type=int, default=5, help="number of policy alternatives tested on refuted plies")
    parser.add_argument("--refute-threshold", type=int, default=-180,
                        help="downstream eval threshold triggering refutation-aware alternative search")
    parser.add_argument("--extend-nodes", type=int, default=120000, help="Rapfi budget for repaired counter-lines")
    parser.add_argument("--and-nodes", type=int, default=24000, help="Rapfi budget for opponent AND-node replies")
    parser.add_argument("--procs", type=int, default=16)
    parser.add_argument("--max-ply", type=int, default=24)
    parser.add_argument("--extend-rounds", type=int, default=4,
                        help="number of AND->OR extension rounds (each round adds +2 plies)")
    parser.add_argument("--extend-width", type=int, default=4,
                        help="number of opponent replies expanded per repaired line")
    parser.add_argument("--model-pt", default=str(ROOT / "training/runs/mix192-p4-stage21-v3/model.pt"))
    parser.add_argument("--model-hidden", type=int, default=1024)
    parser.add_argument("--drop-legacy-ply0", action="store_true", default=True)
    parser.add_argument("--keep-legacy-ply0", action="store_false", dest="drop_legacy_ply0")
    parser.add_argument("--proactive-white-traps", action="store_true",
                        help="also trace all 26 White mainlines in-book and backtrack-repair hidden traps (<= -450)")
    parser.add_argument("--merge-wins", action="append", default=[],
                        help="priority-ordered BOOK_PATH,GAMES_JSONL pairs whose winning paths are merged and locked")
    parser.add_argument("--guard-shallow-mates", action="store_true", default=True,
                        help="after repair, run a quick safety pass if any unlocked White mainline still hits <=-20000 by ply 16")
    parser.add_argument("--no-guard-shallow-mates", action="store_false", dest="guard_shallow_mates")
    parser.add_argument("--exclude", type=Path, action="append", default=[])
    parser.add_argument("--engine", default=str(ROOT / "enemy/rapfi/pbrain-rapfi-windows-avx512vnni.exe"))
    args = parser.parse_args()

    exclude_paths = list(args.exclude)
    if not exclude_paths:
        exclude_paths = [p for p in sorted((ROOT / "data/openings").glob("*.json")) if p.name != "renju-26.json"]
    excluded_fams, excluded_keys = load_eval_exclusion_sets(exclude_paths, protect_renju26=True)

    t0 = time.time()
    entries = load_gbook(args.in_book)
    entries, rem_eval, rem_leg = purge_excluded_and_legacy(entries, excluded_keys, args.drop_legacy_ply0)
    print(f"[repair] loaded {args.in_book}: kept={len(entries):,} (purged eval={rem_eval}, legacy_ply0={rem_leg})",
          flush=True)

    locked_keys = set()
    if args.merge_wins:
        win_sources = []
        for spec in args.merge_wins:
            parts = spec.split(",", 1)
            if len(parts) != 2:
                raise ValueError(f"--merge-wins expects BOOK_PATH,GAMES_JSONL, got: {spec}")
            win_sources.append((parts[0].strip(), parts[1].strip()))
        locked_keys, won_pairs, n_copied, n_conf = merge_winning_paths(
            entries, win_sources, args.max_ply, excluded_keys
        )
        n_wb = sum(1 for _, s in won_pairs if s == "black")
        n_ww = sum(1 for _, s in won_pairs if s == "white")
        print(f"[repair] merge-wins locked {len(locked_keys)} keys from {len(won_pairs)} winning games "
              f"(black={n_wb}, white={n_ww}, copied={n_copied}, conflicts={n_conf})", flush=True)

    lost_games = extract_lost_games(args.games, args.max_ply, excluded_fams, side_filter=args.side)
    if args.proactive_white_traps:
        pro_traps = extract_proactive_white_traps(entries, args.max_ply, excluded_fams, trap_eval=-450)
        print(f"[repair] proactive White mainline traps detected: {len(pro_traps)}", flush=True)
        lost_games.extend(pro_traps)
    unique_dec = {}
    for lg in lost_games:
        for d in lg["decisions"]:
            if d["key"] in locked_keys:
                continue
            unique_dec.setdefault(d["key"], (d["key"], d["t"], d["prefix"], lg["opening_id"]))
    print(f"[repair] scanned {len(lost_games)} losses (side={args.side}) -> "
          f"{len(unique_dec)} unlocked decision positions (<= ply {args.max_ply})", flush=True)
    if not unique_dec:
        count, nbytes = write_gbook(entries, args.out, args.max_ply)
        print(json.dumps({"entries": count, "bytes": nbytes, "repaired": 0, "added": 0}), flush=True)
        return

    engine = Path(args.engine).resolve()
    device = "cuda" if torch.cuda.is_available() else "cpu"
    sd = torch.load(args.model_pt, map_location=device, weights_only=True)
    vp = int(sd["w1"].shape[1]) if "w1" in sd else 6
    pp = int(sd["wp"].shape[1]) if ("wp" in sd and sd["wp"].ndim == 3) else 1
    model = LineNet(hidden=args.model_hidden, val_phases=vp, pol_phases=pp).to(device)
    model.load_state_dict(sd)
    model.eval()
    model.fake_quant = True

    # Stage 1: high-node baseline re-eval on all loss decision positions
    batch = [(k, t, mvs) for k, t, mvs, _ in unique_dec.values()]
    re_eval = eval_batch_rapfi(engine, args.nodes, args.procs, batch, tag="repair-hi")

    overwritten = 0
    alt_escapes = 0
    added = 0
    and_frontier = []
    seen_and = set()

    def queue_and_child(prefix, mv, flags):
        if (flags & FLAG_PROVEN_WIN) or len(prefix) + 1 >= args.max_ply:
            return
        child_and = list(prefix) + [mv]
        pos = Position(15, "course2025", COURSE)
        for r, c in child_and:
            if pos.result != "ongoing" or not pos.is_legal(r, c):
                return
            pos.play(r, c)
        if pos.result == "ongoing":
            ak, _ = canonical_key_and_t(child_and)
            if ak not in seen_and:
                seen_and.add(ak)
                and_frontier.append(child_and)

    # First apply unconditional high-node improvements (never overwrite locked winning keys)
    for k, (cr, cc, ev, flags, mvs, mv) in re_eval.items():
        if k in locked_keys:
            continue
        old = entries.get(k)
        if should_overwrite_entry(old, (cr, cc), ev, flags):
            if old is None:
                added += 1
            elif (old[1], old[2]) != (cr, cc):
                overwritten += 1
            entries[k] = (k, cr, cc, flags, len(mvs), ev)
            queue_and_child(mvs, mv, flags)

    # Stage 2: Refutation-aware minimax backtracking (exclude played losing moves when downstream fails)
    if args.alt_width > 0:
        # Collect candidate alternative child positions for all unlocked potentially refuted decision nodes
        alt_queries = {}   # child_key -> (child_key, child_t, child_moves)
        node_alts = {}     # decision_key -> list of (alt_mv, child_key)
        refute_prefixes = []
        refute_meta = []
        for lg in lost_games:
            for d in lg["decisions"]:
                k = d["key"]
                if k in locked_keys or k in node_alts:
                    continue
                refute_prefixes.append(d["prefix"])
                refute_meta.append((k, d["played"]))
        if refute_prefixes:
            pol_cands = gpu_topk_replies(model, device, refute_prefixes, lambda _p: args.alt_width + 2)
            for (k, played_mv), prefix, cands in zip(refute_meta, refute_prefixes, pol_cands):
                alts = []
                for mv in cands:
                    if mv == played_mv:
                        continue
                    child = list(prefix) + [mv]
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
                    alt_queries.setdefault(ck, (ck, ct, child))
                    alts.append((mv, ck))
                    if len(alts) >= args.alt_width:
                        break
                node_alts[k] = alts

        print(f"[repair] refutation-escape batch: {len(alt_queries)} alternative child positions @ {args.alt_nodes} nodes",
              flush=True)
        alt_res = eval_batch_rapfi(engine, args.alt_nodes, args.procs, list(alt_queries.values()), tag="repair-alt")

        # Backtrack per lost game from deepest decision back toward ply 3
        for lg in lost_games:
            op_id = lg["opening_id"]
            # Real game ended in loss; initialize downstream penalty based on how fast we lost
            downstream_ev = -800 if lg["total_plies"] <= 45 else -350
            for d in reversed(lg["decisions"]):
                k, t, prefix, played_mv = d["key"], d["t"], d["prefix"], d["played"]
                if k in locked_keys:
                    # Locked winning node: never overwrite; stop propagating downstream loss above it
                    downstream_ev = 0
                    continue
                cur = entries.get(k)
                cur_ev = cur[5] if cur is not None else -300
                # True minimax score of the played move is at most min(cur_ev, downstream_ev)
                played_true_ev = min(cur_ev, downstream_ev)
                cur_mv_is_played = False
                if cur is not None:
                    pr, pc = d4_apply(t, played_mv[0], played_mv[1])
                    cur_mv_is_played = (cur[1] == pr and cur[2] == pc)

                # If our book currently repeats the refuted losing move (or has bad eval), seek best escape
                if cur_mv_is_played and played_true_ev <= args.refute_threshold:
                    best_alt = None
                    best_ev = -30001
                    best_flags = 0
                    for alt_mv, ck in node_alts.get(k, ()):
                        if ck not in alt_res:
                            continue
                        _, _, opp_ev, opp_flags, _, _ = alt_res[ck]
                        if opp_flags & FLAG_PROVEN_WIN:
                            my_ev, my_flags = -30000, 0
                        elif opp_ev <= -20000:
                            my_ev, my_flags = 30000, FLAG_PROVEN_WIN
                        else:
                            my_ev, my_flags = -opp_ev, 0
                        if my_ev > best_ev:
                            best_ev = my_ev
                            best_alt = alt_mv
                            best_flags = my_flags
                    if best_alt is not None and (best_ev >= played_true_ev + 30 or best_ev >= -160):
                        cr, cc = d4_apply(t, best_alt[0], best_alt[1])
                        entries[k] = (k, cr, cc, best_flags, len(prefix), best_ev)
                        alt_escapes += 1
                        print(f"[repair-ESCAPE] {op_id} ({lg['side']}) ply={len(prefix)+1}: "
                              f"refuted_ev={played_true_ev} -> alt_ev={best_ev} flags={best_flags}", flush=True)
                        queue_and_child(prefix, best_alt, best_flags)
                        downstream_ev = best_ev
                    else:
                        # No escape at this ply: propagate refuted score upward to earlier ply!
                        downstream_ev = max(played_true_ev, best_ev)
                else:
                    # Already switched to a different move in Stage 1 (or healthy line)
                    downstream_ev = cur_ev

    print(f"[repair] backtrack pass done: overwritten={overwritten}, alt_escapes={alt_escapes}, "
          f"added={added}, extension_roots={len(and_frontier)}", flush=True)

    # Stage 3: Extend all repaired & escaped lines against strong opponent replies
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
            if ck in locked_keys:
                continue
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

    # Optional post-pass: guard against any newly-exposed shallow White mainline mates (<= -20000 by ply 16)
    shallow_fixed = 0
    if args.guard_shallow_mates and args.alt_width > 0:
        shallow_traps = extract_proactive_white_traps(entries, min(16, args.max_ply), excluded_fams, trap_eval=-20000)
        shallow_traps = [
            tr for tr in shallow_traps
            if any(d["key"] not in locked_keys for d in tr["decisions"])
        ]
        if shallow_traps:
            print(f"[repair-guard] detected {len(shallow_traps)} unlocked shallow White mates (<= ply 16): "
                  f"{[tr['opening_id'] for tr in shallow_traps]}", flush=True)
            g_queries = {}
            g_alts = {}
            g_prefixes = []
            g_meta = []
            for tr in shallow_traps:
                for d in tr["decisions"]:
                    k = d["key"]
                    if k in locked_keys or k in g_alts:
                        continue
                    g_prefixes.append(d["prefix"])
                    g_meta.append((k, d["played"]))
            if g_prefixes:
                g_cands = gpu_topk_replies(model, device, g_prefixes, lambda _p: args.alt_width + 2)
                for (k, played_mv), prefix, cands in zip(g_meta, g_prefixes, g_cands):
                    alts = []
                    for mv in cands:
                        if mv == played_mv:
                            continue
                        child = list(prefix) + [mv]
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
                        g_queries.setdefault(ck, (ck, ct, child))
                        alts.append((mv, ck))
                        if len(alts) >= args.alt_width:
                            break
                    g_alts[k] = alts
                g_res = eval_batch_rapfi(engine, args.alt_nodes, args.procs, list(g_queries.values()), tag="guard-alt")
                for tr in shallow_traps:
                    downstream_ev = -30000
                    for d in reversed(tr["decisions"]):
                        k, t, prefix = d["key"], d["t"], d["prefix"]
                        if k in locked_keys:
                            break
                        best_alt = None
                        best_ev = -30001
                        best_flags = 0
                        for alt_mv, ck in g_alts.get(k, ()):
                            if ck not in g_res:
                                continue
                            _, _, opp_ev, opp_flags, _, _ = g_res[ck]
                            my_ev = -30000 if (opp_flags & FLAG_PROVEN_WIN) else (30000 if opp_ev <= -20000 else -opp_ev)
                            my_flags = FLAG_PROVEN_WIN if my_ev == 30000 else 0
                            if my_ev > best_ev:
                                best_ev, best_alt, best_flags = my_ev, alt_mv, my_flags
                        if best_alt is not None and best_ev > -20000:
                            cr, cc = d4_apply(t, best_alt[0], best_alt[1])
                            entries[k] = (k, cr, cc, best_flags, len(prefix), best_ev)
                            shallow_fixed += 1
                            print(f"[repair-guard] ESCAPED {tr['opening_id']} ply={len(prefix)+1}: "
                                  f"-> alt_ev={best_ev}", flush=True)
                            break

    # Final strict zero-leakage assertion against all excluded eval JSONs
    leaks = sum(1 for k in entries if k in excluded_keys)
    if leaks > 0:
        raise RuntimeError(f"Zero-leakage assertion failed: {leaks} eval keys found in book!")

    max_ply_out = max([args.max_ply] + [e[4] for e in entries.values()])
    count, nbytes = write_gbook(entries, args.out, max_ply_out)
    dt = time.time() - t0
    print(json.dumps({
        "entries": count, "bytes": nbytes, "max_ply": max_ply_out,
        "locked_keys": len(locked_keys), "overwritten": overwritten,
        "alt_escapes": alt_escapes, "shallow_fixed": shallow_fixed,
        "added": added, "eval_leaks": leaks, "seconds": round(dt, 1),
    }), flush=True)


if __name__ == "__main__":
    main()
