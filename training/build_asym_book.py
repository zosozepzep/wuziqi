"""Build a scalable external binary D4-symmetric opening book (.gbook, magic 'GBK1')
using asymmetric multi-branch expansion (OR = single best move via AVX-512 VNNI Rapfi,
AND = Top-K opponent replies from GPU policy + Rapfi best reply + optional enemy game seeds).

Strictly excludes held-out evaluation opening families (all 8 D4 symmetries).
"""
import argparse
import json
import os
import queue
import re
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path

import numpy as np
import torch

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "tools"))
from game_record import Position  # noqa: E402
from generate_openings import family  # noqa: E402
from training.build_book import (  # noqa: E402
    COURSE,
    canonical_key_and_t,
    d4_apply,
    d4_inv,
)
from training.model import LineNet  # noqa: E402

EVAL_RE = re.compile(r"Speed \S+ \| Depth \S+ \| Eval (\S+) \|")
MOVE_RE = re.compile(r"^\s*(\d+),(\d+)\s*$")
FLAG_PROVEN_WIN = 1


def parse_eval_and_proven(text):
    if not text:
        return 0, 0
    if "M" in text:
        if text.startswith("-"):
            return -30000, 0
        return 30000, FLAG_PROVEN_WIN
    try:
        v = int(text)
        return max(-30000, min(30000, v)), 0
    except ValueError:
        return 0, 0


class PersistentRapfiEval:
    def __init__(self, engine, nodes, timeout_s=10.0):
        self.engine = str(engine)
        self.nodes = int(nodes)
        self.timeout_s = float(timeout_s)
        self.proc = None
        self._q = None
        self._start()

    def _reader(self, proc, q):
        try:
            for line in proc.stdout:
                q.put(line)
        except Exception:
            pass
        finally:
            q.put(None)

    def _readline(self, deadline):
        rem = deadline - time.monotonic()
        if rem <= 0:
            raise TimeoutError("Rapfi query timed out")
        try:
            return self._q.get(timeout=rem)
        except queue.Empty:
            raise TimeoutError("Rapfi query timed out")

    def _start(self):
        self.close()
        self.proc = subprocess.Popen(
            [self.engine],
            cwd=os.path.dirname(self.engine),
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
            bufsize=1,
        )
        self._q = queue.Queue()
        threading.Thread(target=self._reader, args=(self.proc, self._q), daemon=True).start()
        self.proc.stdin.write(
            f"START 15\nINFO rule 4\nINFO thread_num 1\nINFO max_memory 67108864\n"
            f"INFO max_node {self.nodes}\nINFO timeout_turn 5000\n"
            f"INFO timeout_match 100000000\nINFO time_left 100000000\n"
        )
        self.proc.stdin.flush()
        deadline = time.monotonic() + 10.0
        while True:
            line = self._readline(deadline)
            if line is None:
                raise RuntimeError("Rapfi exited during START")
            if line.strip() == "OK":
                break

    def query(self, moves):
        try:
            lines = ["RESTART", "BOARD"]
            n = len(moves)
            for idx, (row, col) in enumerate(moves):
                lines.append(f"{col},{row},{1 if idx % 2 == n % 2 else 2}")
            lines.append("DONE")
            self.proc.stdin.write("\n".join(lines) + "\n")
            self.proc.stdin.flush()
            last_eval = None
            deadline = time.monotonic() + self.timeout_s
            while True:
                line = self._readline(deadline)
                if line is None:
                    self._start()
                    return None
                s = line.strip()
                if s.startswith(("ERROR", "UNKNOWN")):
                    self._start()
                    return None
                m_ev = EVAL_RE.search(s)
                if m_ev:
                    last_eval = m_ev.group(1)
                m_mv = MOVE_RE.match(s)
                if m_mv:
                    mv = (int(m_mv.group(2)), int(m_mv.group(1)))
                    ev, flags = parse_eval_and_proven(last_eval)
                    return mv, ev, flags
        except Exception:
            try:
                self._start()
            except Exception:
                pass
            return None

    def close(self):
        if self.proc is not None:
            try:
                self.proc.stdin.write("END\n")
                self.proc.stdin.flush()
            except Exception:
                pass
            try:
                self.proc.terminate()
                self.proc.wait(timeout=2)
            except Exception:
                pass
            self.proc = None


def eval_batch_rapfi(engine, nodes, procs, items, tag="or"):
    """items: list of (key, t, moves). Returns dict key -> (cmv_r, cmv_c, ev, flags, moves, mv)."""
    results = {}
    lock = threading.Lock()
    idx = [0]
    t0 = time.time()

    def worker():
        rapfi = PersistentRapfiEval(engine, nodes)
        try:
            while True:
                with lock:
                    i = idx[0]
                    if i >= len(items):
                        return
                    idx[0] += 1
                    key, t, moves = items[i]
                if len(moves) == 0:
                    mv, ev, flags = (7, 7), 0, 0
                else:
                    res = rapfi.query(moves)
                    if res is None:
                        continue
                    mv, ev, flags = res
                pos = Position(15, "course2025", COURSE)
                ok = True
                for r, c in moves:
                    pos.play(r, c)
                if not pos.is_legal(*mv):
                    ok = False
                if ok:
                    cmv = d4_apply(t, mv[0], mv[1])
                    with lock:
                        results[key] = (cmv[0], cmv[1], ev, flags, moves, mv)
                with lock:
                    done = len(results)
                    if done > 0 and done % 500 == 0:
                        dt = time.time() - t0
                        print(f"[{tag}] {done}/{len(items)} ({done/dt:.1f}/s, {dt:.1f}s)", flush=True)
        finally:
            rapfi.close()

    threads = [threading.Thread(target=worker, daemon=True) for _ in range(procs)]
    for th in threads:
        th.start()
    for th in threads:
        th.join()
    return results


@torch.no_grad()
def gpu_topk_replies(model, device, positions, k_func):
    """For each moves list in positions, return up to k legal candidate replies via GPU policy."""
    if not positions:
        return []
    n = len(positions)
    boards = np.zeros((n, 15, 15), dtype=np.uint8)
    sides = np.empty(n, dtype=np.uint8)
    for i, moves in enumerate(positions):
        for j, (r, c) in enumerate(moves):
            boards[i, r, c] = 1 + (j & 1)
        sides[i] = 1 + (len(moves) & 1)

    out = []
    batch = 1024
    for start in range(0, n, batch):
        end = min(n, start + batch)
        b_t = torch.from_numpy(boards[start:end]).to(device)
        s_t = torch.from_numpy(sides[start:end]).to(device)
        _, policy = model(b_t, s_t)
        # Mask occupied squares
        occ = (b_t.reshape(end - start, -1) != 0)
        policy = policy.masked_fill(occ, -1e9)
        top_idx = torch.topk(policy, k=10, dim=1).indices.cpu().numpy()
        for local_i in range(end - start):
            moves = positions[start + local_i]
            k_target = k_func(len(moves))
            pos = Position(15, "course2025", COURSE)
            for r, c in moves:
                pos.play(r, c)
            cands = []
            for flat in top_idx[local_i]:
                r, c = divmod(int(flat), 15)
                if pos.is_legal(r, c):
                    cands.append((r, c))
                    if len(cands) >= k_target:
                        break
            out.append(cands)
    return out


def parse_existing_c_book(path):
    """Import existing entries from src/ai/opening_book.c so nothing already built is lost."""
    p = Path(path)
    if not p.exists():
        return {}
    entry_re = re.compile(r"\{UINT64_C\(0x([0-9a-fA-F]+)\),\s*(\d+),\s*(\d+)\}")
    out = {}
    for m in entry_re.finditer(p.read_text(encoding="ascii")):
        key = int(m.group(1), 16)
        r, c = int(m.group(2)), int(m.group(3))
        out[key] = (key, r, c, 0, 0, 0)
    return out


def load_gbook(path):
    """Load an existing GBK1 binary book for incremental resume."""
    p = Path(path)
    if not p.exists():
        return {}
    data = p.read_bytes()
    if len(data) < 24 or data[:4] != b"GBK1":
        raise ValueError(f"invalid GBK1 file: {path}")
    _, version, _, _, count = struct.unpack_from("<4sIIIQ", data, 0)
    if version != 1:
        raise ValueError(f"unsupported GBK1 version: {version}")
    out = {}
    off = 24
    for _ in range(count):
        key, r, c, flags, ply, ev = struct.unpack_from("<QBBBBi", data, off)
        out[key] = (key, r, c, flags, ply, ev)
        off += 16
    return out


def write_gbook(entries_dict, out_path, max_ply):
    """Write sorted GBK1 binary opening book (24-byte header + 16-byte entries) atomically."""
    items = sorted(entries_dict.values(), key=lambda x: x[0])
    out = Path(out_path)
    out.parent.mkdir(parents=True, exist_ok=True)
    tmp = out.with_suffix(out.suffix + ".tmp")
    with open(tmp, "wb") as f:
        f.write(struct.pack("<4sIIIQ", b"GBK1", 1, int(max_ply), 0, len(items)))
        for key, r, c, flags, ply, ev in items:
            f.write(struct.pack("<QBBBBi", key, r, c, flags, ply, int(ev)))
    os.replace(tmp, out)
    return len(items), out.stat().st_size


def dropout_child_cost(parent_cost, reply_rank, parent_abs_eval, ply, our_parity=0):
    """Drop-out Expansion path cost: prioritizes likely, contested, shallow-to-deep main lines."""
    rank_pen = 0.0 if reply_rank == 0 else (1.2 + 0.85 * (reply_rank - 1))
    eval_pen = min(4.0, abs(int(parent_abs_eval)) / 250.0)
    ply_pen = 0.45
    white_bonus = -0.15 if (our_parity == 1 and abs(int(parent_abs_eval)) <= 250) else 0.0
    return round(float(parent_cost) + rank_pen + eval_pen + ply_pen + white_bonus, 4)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nodes", type=int, default=60000, help="Rapfi nodes for OR-node best move")
    parser.add_argument("--and-nodes", type=int, default=12000, help="Rapfi nodes for AND-node strongest reply")
    parser.add_argument("--procs", type=int, default=16)
    parser.add_argument("--max-ply", type=int, default=24)
    parser.add_argument("--max-entries", type=int, default=45000)
    parser.add_argument("--branch-profile", choices=["standard", "wide", "xwide"], default="standard",
                        help="AND-node branching width profile")
    parser.add_argument("--focus-eval", type=int, default=350,
                        help="at deep plies, narrow AND branching to top-1 when |eval| exceeds this threshold")
    parser.add_argument("--model-pt", default=str(ROOT / "training/runs/mix192-p4-stage21-v3/model.pt"))
    parser.add_argument("--model-hidden", type=int, default=1024)
    parser.add_argument("--merge-c-book", default="", help="optional legacy C opening_book.c (deprecated)")
    parser.add_argument("--resume-gbook", default="", help="existing .gbook to reuse already-evaluated OR nodes")
    parser.add_argument("--drop-legacy-ply0", action="store_true", default=True,
                        help="purge legacy ply=0 entries inherited from removed static C book")
    parser.add_argument("--keep-legacy-ply0", action="store_false", dest="drop_legacy_ply0")
    parser.add_argument("--seed-games", nargs="*", default=[], help="games.jsonl files for Book Learning seeds")
    parser.add_argument("--exclude", type=Path, action="append", default=[])
    parser.add_argument("--engine", default=str(ROOT / "enemy/rapfi/pbrain-rapfi-windows-avx512vnni.exe"))
    parser.add_argument("--out", required=True)
    args = parser.parse_args()

    exclude_paths = list(args.exclude)
    if not exclude_paths:
        exclude_paths = [p for p in sorted((ROOT / "data/openings").glob("*.json")) if p.name != "renju-26.json"]
    renju26_raw = json.loads((ROOT / "data/openings/renju-26.json").read_text(encoding="utf-8"))["openings"]
    renju26_fams = {family([tuple(m) for m in o["moves"]], 15) for o in renju26_raw}
    renju26_keys = {canonical_key_and_t([tuple(m) for m in o["moves"]])[0] for o in renju26_raw}
    excluded = set()
    excluded_keys = set()
    for p in exclude_paths:
        if p.exists():
            for o in json.loads(p.read_text(encoding="utf-8")).get("openings", []):
                mvs = [tuple(m) for m in o["moves"]]
                if len(mvs) >= 2:
                    fam = family(mvs, 15)
                    ek, _ = canonical_key_and_t(mvs)
                    # Keep the 26 official 3-ply classic openings protected (dev.json shares diagonal=indirect-07)
                    if fam in renju26_fams or ek in renju26_keys:
                        continue
                    excluded.add(fam)
                    excluded_keys.add(ek)

    engine = Path(args.engine).resolve()
    t0 = time.time()

    device = "cuda" if torch.cuda.is_available() else "cpu"
    sd = torch.load(args.model_pt, map_location=device, weights_only=True)
    vp = int(sd["w1"].shape[1]) if "w1" in sd else 6
    pp = int(sd["wp"].shape[1]) if ("wp" in sd and sd["wp"].ndim == 3) else 1
    model = LineNet(hidden=args.model_hidden, val_phases=vp, pol_phases=pp).to(device)
    model.load_state_dict(sd)
    model.eval()
    model.fake_quant = True

    # Start with optional resume .gbook (purging any excluded eval keys & optional legacy ply=0)
    all_entries = parse_existing_c_book(args.merge_c_book) if args.merge_c_book else {}
    resumed_high = {}  # key -> entry for positions with exact ply metadata (already Rapfi-evaluated)
    purged_eval = 0
    purged_legacy = 0
    if args.resume_gbook and Path(args.resume_gbook).exists():
        loaded = load_gbook(args.resume_gbook)
        for k, entry in loaded.items():
            if k in excluded_keys:
                purged_eval += 1
                continue
            if args.drop_legacy_ply0 and entry[4] == 0:
                purged_legacy += 1
                continue
            all_entries[k] = entry
            if entry[4] > 0:  # ply > 0 means evaluated by build_asym_book with Rapfi
                resumed_high[k] = entry
    print(f"[asym] initial entries: {len(all_entries)} (reusable Rapfi OR: {len(resumed_high)}, "
          f"purged eval={purged_eval}, legacy_ply0={purged_legacy})", flush=True)

    # Seed frontier: ply 0, ply 1, ply 2 (direct & indirect), and all 26 classic Renju 3-ply openings
    seed_positions = []
    seen_seed = set()

    def add_seed(moves):
        if len(moves) > args.max_ply:
            return
        pos = Position(15, "course2025", COURSE)
        try:
            for r, c in moves:
                if pos.result != "ongoing" or not pos.is_legal(r, c):
                    return
                pos.play(r, c)
        except ValueError:
            return
        if pos.result != "ongoing":
            return
        if moves and family(moves, 15) in excluded:
            return
        key, t = canonical_key_and_t(moves)
        if key not in seen_seed:
            seen_seed.add(key)
            seed_positions.append((key, t, list(moves)))

    add_seed([])
    add_seed([(7, 7)])
    add_seed([(7, 7), (6, 7)])
    add_seed([(7, 7), (6, 8)])
    renju26 = json.loads((ROOT / "data/openings/renju-26.json").read_text(encoding="utf-8"))["openings"]
    for o in renju26:
        add_seed([tuple(m) for m in o["moves"]])

    # Book Learning: ingest opponent variations from real games up to max_ply
    game_seed_cnt = 0
    game_seed_keys = set()
    for gp in args.seed_games:
        p = Path(gp)
        if not p.exists():
            continue
        for line in p.read_text(encoding="utf-8").splitlines():
            if not line.strip():
                continue
            g = json.loads(line)
            ms = [(m["row"], m["col"]) for m in g["moves"]]
            for plen in range(3, min(len(ms), args.max_ply) + 1):
                before = len(seen_seed)
                add_seed(ms[:plen])
                if len(seen_seed) > before:
                    game_seed_cnt += 1
                if plen < args.max_ply:
                    gk, _ = canonical_key_and_t(ms[:plen])
                    game_seed_keys.add(gk)

    print(f"[asym] initial seeds: {len(seed_positions)} (incl. {game_seed_cnt} game-learning positions)", flush=True)

    # Helper to split OR items into cached (reused from resume_gbook) vs fresh Rapfi calls
    def resolve_or_batch(items, tag):
        resolved = {}
        to_eval = []
        for ck, ct, moves in items:
            cached = resumed_high.get(ck)
            if cached is not None and cached[4] == len(moves):
                _, cr, cc, flags, _, ev = cached
                mv = d4_inv(ct, cr, cc)
                resolved[ck] = (cr, cc, ev, flags, moves, mv)
            else:
                to_eval.append((ck, ct, moves))
        if to_eval:
            fresh = eval_batch_rapfi(engine, args.nodes, args.procs, to_eval, tag=tag)
            resolved.update(fresh)
        return resolved, len(items) - len(to_eval)

    # Evaluate seeds first (reusing any already-evaluated nodes from resume_gbook)
    or_evaluated = set()
    seed_res, seed_reused = resolve_or_batch(seed_positions, tag="seed-or")
    print(f"[asym] seeds resolved: {len(seed_res)} (reused {seed_reused}, newly evaluated {len(seed_res) - seed_reused})", flush=True)
    for key, (cr, cc, ev, flags, moves, mv) in seed_res.items():
        all_entries[key] = (key, cr, cc, flags, len(moves), ev)
        or_evaluated.add(key)

    # Build dual-perspective Drop-out Expansion frontiers from the 26 classic openings
    and_queue = []  # list of (path_cost, our_parity, moves, parent_abs_eval)
    seen_and = {}   # (our_parity, key) -> best path_cost seen

    def push_and(our_parity, moves, parent_abs_eval=0, path_cost=0.0):
        if len(moves) >= args.max_ply:
            return
        key, _ = canonical_key_and_t(moves)
        tag_k = (our_parity, key)
        prev = seen_and.get(tag_k)
        if prev is not None and prev <= path_cost:
            return
        seen_and[tag_k] = path_cost
        and_queue.append((path_cost, our_parity, moves, parent_abs_eval))

    for o in renju26:
        m3 = [tuple(m) for m in o["moves"]]
        push_and(0, m3, 0, 0.0)
        k3, _ = canonical_key_and_t(m3)
        if k3 in seed_res:
            _, _, ev3, _, _, mv3 = seed_res[k3]
            push_and(1, m3 + [mv3], abs(ev3), 0.2)

    # Also expand after Book Learning seed moves so opponent counter-lines get deep coverage
    for gk in game_seed_keys:
        if gk not in seed_res:
            continue
        _, _, ev_g, flags_g, moves_g, mv_g = seed_res[gk]
        if flags_g & FLAG_PROVEN_WIN:
            continue
        child_and = moves_g + [mv_g]
        if len(child_and) < args.max_ply:
            pos = Position(15, "course2025", COURSE)
            ok = True
            for r, c in child_and:
                if pos.result != "ongoing" or not pos.is_legal(r, c):
                    ok = False
                    break
                pos.play(r, c)
            if ok and pos.result == "ongoing":
                # Give real-game Book Learning lines top priority (small initial path cost)
                push_and(len(moves_g) % 2, child_and, abs(ev_g), 0.1 * len(child_and))

    def k_for_node(ply, parent_abs_eval):
        if args.branch_profile == "xwide":
            if ply <= 4:
                return 12
            if ply <= 6:
                return 8
            if ply <= 8:
                return 6
            if ply <= 12:
                return 4
            if ply <= 16:
                return 3
            return 1 if parent_abs_eval > args.focus_eval else 2
        if args.branch_profile == "wide":
            if ply <= 4:
                return 10
            if ply <= 6:
                return 7
            if ply <= 8:
                return 5
            if ply <= 11:
                return 3
            if ply <= 15:
                return 2
            return 1 if parent_abs_eval > args.focus_eval else 2
        if ply <= 4:
            return 7
        if ply <= 6:
            return 4
        if ply <= 8:
            return 3
        if ply <= 13:
            return 2
        # Deep plies (14..23): focus width=2 on contested lines, narrow decisive lines to top-1
        return 1 if parent_abs_eval > args.focus_eval else 2

    round_idx = 0
    while and_queue and len(all_entries) < args.max_entries:
        round_idx += 1
        rem_budget = args.max_entries - len(all_entries)
        # Drop-out Expansion: pop lowest cumulative path cost first (tie-break by ply & eval closeness)
        and_queue.sort(key=lambda x: (x[0], len(x[2]), x[3]))
        max_and_batch = max(400, min(len(and_queue), rem_budget + 500, 4000))
        cur_and = and_queue[:max_and_batch]
        and_queue = and_queue[max_and_batch:]

        and_moves_list = [m for _, _, m, _ in cur_and]
        and_k_list = [k_for_node(len(m), pev) for _, _, m, pev in cur_and]
        # Compute GPU policy replies with per-item K
        k_iter = iter(and_k_list)
        gpu_replies = gpu_topk_replies(model, device, and_moves_list, lambda _ply: next(k_iter))

        # Query Rapfi's #1 strongest reply on every AND position (reuse resumed entries when available)
        and_rapfi_res = {}
        and_to_eval = []
        and_seen_local = set()
        for moves in and_moves_list:
            k, t = canonical_key_and_t(moves)
            if k in and_seen_local:
                continue
            and_seen_local.add(k)
            cached = resumed_high.get(k)
            if cached is not None and cached[4] == len(moves):
                _, cr, cc, flags, _, ev = cached
                and_rapfi_res[k] = (cr, cc, ev, flags, moves, d4_inv(t, cr, cc))
            else:
                and_to_eval.append((k, t, moves))
        if and_to_eval:
            fresh_and = eval_batch_rapfi(engine, args.and_nodes, args.procs, and_to_eval, tag=f"r{round_idx}-and")
            and_rapfi_res.update(fresh_and)
            for k, (cr, cc, ev, flags, moves, mv) in fresh_and.items():
                if k not in or_evaluated and k not in excluded_keys:
                    all_entries[k] = (k, cr, cc, flags, len(moves), ev)

        # Collect next OR positions = AND position + each opponent candidate reply
        next_or_items = []
        next_or_meta = {}  # ck -> dict[our_parity -> min child_cost]
        for (parent_cost, our_parity, moves, pev), cands, k_lim in zip(cur_and, gpu_replies, and_k_list):
            k_and, _ = canonical_key_and_t(moves)
            merged_cands = []
            if k_and in and_rapfi_res:
                merged_cands.append(and_rapfi_res[k_and][5])
            for c in cands:
                if c not in merged_cands:
                    merged_cands.append(c)
                if len(merged_cands) >= k_lim + (1 if len(moves) <= 8 else 0):
                    break
            for rank_i, reply in enumerate(merged_cands):
                child = moves + [reply]
                if len(child) > args.max_ply:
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
                if family(child, 15) in excluded:
                    continue
                ck, ct = canonical_key_and_t(child)
                if ck in excluded_keys:
                    continue
                if ck not in or_evaluated and ck not in next_or_meta:
                    if len(next_or_items) + len(all_entries) >= args.max_entries and ck not in resumed_high:
                        continue
                    next_or_items.append((ck, ct, child))
                child_cost = dropout_child_cost(parent_cost, rank_i, pev, len(child), our_parity)
                pmap = next_or_meta.setdefault(ck, {})
                if our_parity not in pmap or child_cost < pmap[our_parity]:
                    pmap[our_parity] = child_cost

        if not next_or_items:
            break

        or_res, or_reused = resolve_or_batch(next_or_items, tag=f"r{round_idx}-or")
        print(f"[asym] round {round_idx}: AND={len(cur_and)} (new_and={len(and_to_eval)}) -> OR={len(or_res)} "
              f"(reused={or_reused}, new={len(or_res)-or_reused}, total={len(all_entries)}, q={len(and_queue)})",
              flush=True)
        for ck, (cr, cc, ev, flags, moves, mv) in or_res.items():
            if ck in excluded_keys:
                continue
            all_entries[ck] = (ck, cr, cc, flags, len(moves), ev)
            or_evaluated.add(ck)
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
                    for our_parity, c_cost in next_or_meta.get(ck, {}).items():
                        push_and(our_parity, child_and, abs(ev), c_cost)

        # Checkpoint after each round
        write_gbook(all_entries, args.out, args.max_ply)

    # Strict final zero-leakage assertion
    leaks = sum(1 for k in all_entries if k in excluded_keys)
    if leaks > 0:
        raise RuntimeError(f"Zero-leakage assertion failed: {leaks} eval keys found in output book!")

    count, nbytes = write_gbook(all_entries, args.out, args.max_ply)
    dt = time.time() - t0
    print(json.dumps({"entries": count, "bytes": nbytes, "max_ply": args.max_ply,
                      "eval_leaks": leaks, "seconds": round(dt, 1)}), flush=True)


if __name__ == "__main__":
    main()
