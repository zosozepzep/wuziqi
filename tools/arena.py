"""Run paired games between versioned engines; no third-party dependencies."""
import argparse
import csv
import hashlib
import json
import platform
import random
import shutil
import statistics
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from engine_process import Engine, EngineError, parse_stats
from game_record import Position, load_openings, validate_record, normalize_options
from yixin_engine import YixinEngine
from rapfi_engine import RapfiEngine

# Engines that are driven through a Python adapter rather than the local text protocol.
ADAPTERS = {"yixin": YixinEngine, "rapfi": RapfiEngine}
CLEAN_TERMINATIONS = frozenset({"normal", "resign", "no_legal_move"})


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def resolve_config(path):
    config = json.loads(path.read_text(encoding="utf-8"))
    config["rules_options"] = normalize_options(config["rules"], config.get("rules_options"))
    root = (path.parent / config.get("root", ".")).resolve()
    for key in ("a", "b"):
        spec = config["engines"][key]
        command = list(spec["command"])
        binary = (root / command[0]).resolve()
        if not binary.is_file():
            found = shutil.which(command[0])
            if not found:
                raise ValueError(f"engine executable does not exist: {command[0]}")
            binary = Path(found).resolve()
        command[0] = str(binary)
        spec["resolved_command"] = command
        spec["sha256"] = sha256(binary)
        protocol = spec.get("protocol", "local")
        if protocol != "local" and protocol not in ADAPTERS:
            raise ValueError(f"unsupported engine protocol: {protocol}")
        if protocol in ADAPTERS:
            spec["resolved_options"] = ADAPTERS[protocol].settings(config, spec.get("options"))
            spec["adapter_sha256"] = sha256(Path(__file__).with_name(f"{protocol}_engine.py"))
        spec["resolved_cwd"] = str((root / spec.get("cwd", ".")).resolve())
        spec["asset_sha256"] = {name: sha256(Path(spec["resolved_cwd"]) / name)
                                for name in spec.get("assets", [])}
    config["openings"] = str((root / config["openings"]).resolve())
    config["resolved_root"] = str(root)
    config["platform"] = platform.platform()
    config["python"] = platform.python_version()
    return config


def command_for(config, key):
    if config["engines"][key].get("protocol") in ADAPTERS:
        return config["engines"][key]["resolved_command"]
    cli_rules = "renju" if config["rules"] == "course2025" else config["rules"]
    command = config["engines"][key]["resolved_command"] + [
        "--mode", "protocol", "--size", str(config["size"]), "--rules", cli_rules,
        "--time-ms", str(config["time_ms"]), "--depth", str(config.get("depth", 12)),
        "--nodes", str(config.get("nodes", 0))]
    if config["rules"] == "course2025":
        options = normalize_options(config["rules"], config.get("rules_options"))
        command += ["--center-first", str(int(options["center_first"])), "--white-opening", options["white_opening"]]
    return command


def final_result(board_result, black, white, draw_white_wins):
    """Match result ("a_win", "b_win" or "draw") for a finished board."""
    if board_result == "draw":
        return white + "_win" if draw_white_wins else "draw"
    return (black if board_result == "black_win" else white) + "_win"


def outcome_matches(engine_outcome, referee_result, draw_white_wins):
    """The referee keeps calling a full board a draw; engines built for the
    2026 rule report it as a white win, frozen baselines still say draw."""
    if engine_outcome == referee_result:
        return True
    return draw_white_wins and referee_result == "draw" and engine_outcome == "white_win"


def play_acknowledged(response, position, side, row, col, draw_white_wins):
    fields = response.split()
    return (len(fields) == 5 and fields[:4] == ["OK", side, str(row + 1), str(col + 1)]
            and outcome_matches(fields[4], position.result, draw_white_wins))


def run_game(config, opening, black, game_id, log_directory):
    white = "b" if black == "a" else "a"
    position = Position(config["size"], config["rules"], config.get("rules_options"))
    record = {"schema_version": 1, "game_id": game_id, "opening_id": opening["id"],
        "opening_family": opening["family"], "size": config["size"], "rules": config["rules"],
        "rules_version": 1, "black": black, "white": white, "seed": config.get("seed", 1),
        "engines": config["engines"], "limits": {k: config.get(k) for k in ("time_ms", "nodes", "depth", "hard_timeout_ms")},
        "moves": [], "result": "incomplete", "termination": "move_limit", "trainable": False}
    draw_white_wins = bool(config.get("draw_white_wins", False))
    if draw_white_wins:
        record["draw_white_wins"] = True
    if position.rules == "course2025":
        record["rules_options"] = position.rules_options
    clients = {}
    responsible = None
    try:
        for key in ("a", "b"):
            responsible = key
            spec = config["engines"][key]
            cwd = spec.get("resolved_cwd", config["resolved_root"])
            if spec.get("protocol") in ADAPTERS:
                clients[key] = ADAPTERS[spec["protocol"]](command_for(config, key), cwd, config, spec.get("options"))
            else:
                clients[key] = Engine(command_for(config, key), cwd,
                                      config.get("hard_timeout_ms", config["time_ms"] + 1000))
            identity = clients[key].detect()
            record.setdefault("identities", {})[key] = identity
        for row, col in opening["moves"]:
            side = position.side_name
            position.play(row, col)
            record["moves"].append({"side": side, "row": row, "col": col, "source": "opening"})
            for key, client in clients.items():
                responsible = key
                response, _ = client.request(f"play {row + 1} {col + 1}")
                if not play_acknowledged(response, position, side, row, col, draw_white_wins):
                    raise EngineError("protocol_error", f"opening acknowledgement: {response}")
        while position.result == "ongoing" and len(position.moves) < config.get("max_moves", position.size ** 2):
            side = position.side_name
            key = black if position.side == 1 else white
            other = "b" if key == "a" else "a"
            responsible = key
            response, elapsed = clients[key].request("genmove")
            fields = response.split()
            if fields == ["ERROR", "no_legal_move"]:
                if position.has_legal_move():
                    raise EngineError("protocol_error", "engine reports no move while legal moves exist")
                record["termination"], record["result"] = "no_legal_move", other + "_win"
                break
            if fields == ["RESIGN", side]:
                record["termination"], record["result"] = "resign", other + "_win"
                record["resigned_engine"] = key
                break
            if len(fields) != 5 or fields[:2] != ["MOVE", side]:
                raise EngineError("protocol_error", f"invalid move response: {response}")
            try:
                row, col = int(fields[2]) - 1, int(fields[3]) - 1
                position.play(row, col)
            except ValueError as exc:
                raise EngineError("illegal_move", str(exc)) from exc
            entry = {"side": side, "row": row, "col": col, "source": key, "wall_ms": round(elapsed, 3)}
            record["moves"].append(entry)
            if position.rules == "course2025" and position.board_reason in ("overline", "double_four", "double_three"):
                raise EngineError("forbidden_move", position.board_reason)
            if not outcome_matches(fields[4], position.result, draw_white_wins):
                raise EngineError("protocol_error", "engine outcome disagrees with independent referee")
            entry["stats"] = clients[key].stats()
            responsible = other
            response, _ = clients[other].request(f"play {row + 1} {col + 1}")
            if not play_acknowledged(response, position, side, row, col, draw_white_wins):
                raise EngineError("protocol_error", f"move acknowledgement: {response}")
        if position.result != "ongoing":
            record["termination"], record["trainable"] = "normal", True
            record["result"] = final_result(position.result, black, white, draw_white_wins)
    except EngineError as exc:
        record["termination"], record["detail"] = exc.reason, str(exc)[:1000]
        record["failed_engine"] = responsible
        record["result"] = ("b" if responsible == "a" else "a") + "_win"
    finally:
        for key, client in clients.items():
            client.close()
            (log_directory / f"{game_id}-{key}.stderr.txt").write_text("\n".join(client.logs) + "\n", encoding="utf-8")
            # Older baselines expose statistics only on stderr. Join logs after exit,
            # when both readers have drained; never race a move against its log line.
            stats = [parse_stats(line) for line in client.logs if line.startswith("search ")]
            entries = [entry for entry in record["moves"] if entry["source"] == key]
            for entry, diagnostic in zip(entries, stats):
                if not entry.get("stats"):
                    entry["stats"] = diagnostic
    record["board_result"] = position.result
    if position.rules == "course2025":
        record["board_reason"] = position.board_reason
    record["peak_rss_bytes"] = {key: client.peak_rss_bytes or None for key, client in clients.items()}
    record["position_sha256"] = position.digest()
    validate_record(record)
    return record


def summarize(records):
    finished = [r for r in records if r["result"] != "incomplete"]
    counts = {result: sum(r["result"] == result for r in records)
              for result in ("a_win", "b_win", "draw", "incomplete")}
    normal = [r for r in records if r["termination"] in CLEAN_TERMINATIONS]
    families = {}
    for record in normal:
        score = 1 if record["result"] == "a_win" else 0.5 if record["result"] == "draw" else 0
        families.setdefault(record["opening_family"], []).append(score)
    # Cluster bootstrap: resample whole opening families, not individual games.
    rng, interval = random.Random(1729), None
    groups = list(families.values())
    if len(groups) >= 2:
        samples = []
        for _ in range(10000):
            selected = [rng.choice(groups) for _ in groups]
            samples.append(sum(map(sum, selected)) / sum(map(len, selected)))
        samples.sort()
        interval = [samples[249], samples[9749]]
    summary = {"games": len(records), **counts, "normal_games": len(normal),
        "a_score_rate": (counts["a_win"] + 0.5 * counts["draw"]) / len(finished) if finished else None,
        "normal_a_score_rate": sum(map(sum, groups)) / len(normal) if normal else None,
        "normal_a_score_95_cluster_ci": interval, "independent_families": len(groups),
        "termination_counts": {reason: sum(r["termination"] == reason for r in records)
                               for reason in sorted({r["termination"] for r in records})}}
    for key in ("a", "b"):
        summary[key + "_peak_rss_bytes"] = max((r.get("peak_rss_bytes", {}).get(key) or 0 for r in records), default=0) or None
        times = sorted(e["wall_ms"] for r in records for e in r["moves"] if e["source"] == key)
        summary[key + "_time_ms"] = {"median": statistics.median(times),
            "p95": times[min(len(times) - 1, int(len(times) * 0.95))], "max": max(times)} if times else None
        summary[key + "_colors"] = {color: {"games": len(subset),
            "score": sum(1 if r["result"] == key + "_win" else 0.5 if r["result"] == "draw" else 0 for r in subset)}
            for color in ("black", "white")
            for subset in [[r for r in finished if r[color] == key]]}
    return summary


def run_match(config, output, jobs=1):
    openings = load_openings(Path(config["openings"]), config["size"], config["rules"], config.get("rules_options"))
    pairs = config.get("pairs", len(openings))
    if type(pairs) is not int or pairs < 1 or pairs > len(openings):
        raise ValueError("pairs must be in 1..number of supplied openings")
    if config["time_ms"] < 0 or config.get("nodes", 0) < 0:
        raise ValueError("negative budget")
    schedule = list(openings)
    random.Random(config.get("seed", 1)).shuffle(schedule)
    output.mkdir(parents=True, exist_ok=False)
    logs = output / "logs"
    logs.mkdir()
    config["opening_sha256"] = sha256(Path(config["openings"]))
    (output / "config.json").write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")
    records = []
    with (output / "games.jsonl").open("w", encoding="utf-8") as games, \
         (output / "moves.csv").open("w", newline="", encoding="utf-8") as statistics_file:
        writer = csv.DictWriter(statistics_file, fieldnames=["game_id", "ply", "side", "engine", "row", "col", "wall_ms", "depth", "nodes", "elapsed_ms", "stop", "tt_hits", "vcf_nodes"])
        writer.writeheader()
        tasks = [(opening, black, f"{index:04d}-{black}")
                 for index, opening in enumerate(schedule[:pairs]) for black in ("a", "b")]
        # Games run concurrently (the work is in the engine processes), but
        # results are consumed in schedule order so every output file has the
        # same layout as a serial run.
        with ThreadPoolExecutor(max_workers=jobs) as pool:
            futures = [pool.submit(run_game, config, opening, black, game_id, logs)
                       for opening, black, game_id in tasks]
            for (opening, black, game_id), future in zip(tasks, futures):
                record = future.result()
                records.append(record)
                games.write(json.dumps(record, separators=(",", ":")) + "\n")
                games.flush()
                for ply, entry in enumerate(record["moves"], 1):
                    row = {"game_id": game_id, "ply": ply, "engine": entry["source"],
                           **{k: entry.get(k, "") for k in ("side", "row", "col", "wall_ms")}}
                    row.update({k: entry.get("stats", {}).get(k, "") for k in ("depth", "nodes", "elapsed_ms", "stop", "tt_hits", "vcf_nodes")})
                    writer.writerow(row)
                statistics_file.flush()
                print(f"{len(records)}/{pairs * 2} {opening['id']} black={black} {record['result']} {record['termination']} plies={len(record['moves'])}", flush=True)
    summary = summarize(records)
    (output / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(summary, indent=2), flush=True)
    return summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True, help="new output directory")
    parser.add_argument("--jobs", type=int, default=1, help="concurrent games, 1..4 (keep low for timed matches)")
    args = parser.parse_args()
    if not 1 <= args.jobs <= 4:
        parser.error("--jobs must be in 1..4")
    try:
        summary = run_match(resolve_config(args.config.resolve()), args.output.resolve(), args.jobs)
        return 0 if set(summary["termination_counts"]) <= CLEAN_TERMINATIONS else 1
    except (ValueError, OSError, KeyError) as exc:
        print(f"arena: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
