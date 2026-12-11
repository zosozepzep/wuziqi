#!/usr/bin/env python3
"""Renju Arena CLI & WebSocket bridge for local gomoku.exe.

Features:
- Connects local gomoku.exe (--mode protocol) to wss://chhaaa.xyz/ws/bot.
- Auto-selects the newest .gbook opening book in data/books/ (--book auto).
- Auto hot-reloads gomoku.exe and .gbook between games when files change on disk.
- Provides convenient subcommands: run, rank, match, register.
"""

from __future__ import annotations

import argparse
import asyncio
from collections import deque
import json
import os
from pathlib import Path
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
from typing import Any

import websockets


REPO_ROOT = Path(__file__).resolve().parent.parent
BOOKS_DIR = REPO_ROOT / "data" / "books"
ENGINE_CANDIDATES = (
    REPO_ROOT / "build-avx512-pgo" / "gomoku.exe",
    REPO_ROOT / "build-avx512" / "gomoku.exe",
    REPO_ROOT / "build" / "gomoku.exe",
)
DEFAULT_TOKEN_FILE = REPO_ROOT / ".arena.token"
DEFAULT_PROFILES_FILE = REPO_ROOT / ".arena.local.json"
DEFAULT_BASE_URL = "https://chhaaa.xyz"
DEFAULT_WS_URL = "wss://chhaaa.xyz/ws/bot"
HTTP_USER_AGENT = "RenjuArenaBridge/1.1"


def find_latest_engine() -> Path:
    existing = [(idx, p) for idx, p in enumerate(ENGINE_CANDIDATES) if p.is_file()]
    if existing:
        # Prefer the newest official build; break ties by build-avx512-pgo > build-avx512 > build.
        _, best = max(existing, key=lambda item: (item[1].stat().st_mtime_ns, -item[0]))
        return best
    return ENGINE_CANDIDATES[0]


def resolve_engine_path(engine_spec: str | Path | None) -> Path:
    if engine_spec is None or str(engine_spec).strip().lower() in ("", "auto"):
        return find_latest_engine()
    return Path(engine_spec)


def default_engine_path() -> Path:
    return find_latest_engine()


def find_latest_book() -> Path | None:
    if not BOOKS_DIR.exists():
        return None
    candidates = [p for p in BOOKS_DIR.glob("*.gbook") if p.is_file()]
    if not candidates:
        return None
    return max(candidates, key=lambda p: (p.stat().st_mtime_ns, p.name))


def resolve_book_path(book_spec: str | None, no_book: bool) -> Path | None:
    if no_book or not book_spec or book_spec.lower() == "none":
        return None
    if book_spec.lower() == "auto":
        return find_latest_book()
    direct = Path(book_spec)
    if direct.exists():
        return direct.resolve()
    in_books = BOOKS_DIR / book_spec
    if in_books.exists():
        return in_books.resolve()
    return direct


def file_mtime_ns(path: Path | None) -> int | None:
    if path is None:
        return None
    try:
        return path.stat().st_mtime_ns
    except OSError:
        return None


class RttTracker:
    """Tracks recent WebSocket round-trip times (hello->hello_ok and move->ack)."""

    def __init__(self, maxlen: int = 16) -> None:
        self._samples: deque[int] = deque(maxlen=maxlen)

    def add(self, rtt_ms: int) -> None:
        clamped = max(1, min(10000, int(rtt_ms)))
        self._samples.append(clamped)

    def p90_ms(self) -> int | None:
        if not self._samples:
            return None
        ordered = sorted(self._samples)
        idx = min(len(ordered) - 1, int((len(ordered) - 1) * 0.90 + 0.999))
        return ordered[idx]

    def avg_ms(self) -> int | None:
        if not self._samples:
            return None
        return int(sum(self._samples) / len(self._samples))


def compute_engine_budget_ms(
    time_ms: int,
    deadline_ms: int | None,
    margin_ms: int,
) -> int:
    """Trust local clock: use fixed timeMs - margin_ms without RTT throttling."""
    del deadline_ms  # Kept for signature compatibility; do not throttle by noisy RTT.
    raw = max(50, int(time_ms))
    return max(50, raw - max(0, int(margin_ms)))


def load_profiles() -> dict[str, Any]:
    if not DEFAULT_PROFILES_FILE.exists():
        return {"default": None, "bots": {}}
    try:
        data = json.loads(DEFAULT_PROFILES_FILE.read_text(encoding="utf-8"))
        if isinstance(data, dict) and isinstance(data.get("bots"), dict):
            return data
    except Exception:
        pass
    return {"default": None, "bots": {}}


def save_profiles(data: dict[str, Any]) -> None:
    DEFAULT_PROFILES_FILE.write_text(
        json.dumps(data, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )


def save_bot_credential(
    name: str,
    token: str,
    bot_id: str | None = None,
    owner: str | None = None,
    set_default: bool = False,
) -> None:
    profiles = load_profiles()
    profiles.setdefault("bots", {})[name] = {
        "id": bot_id,
        "name": name,
        "owner": owner,
        "token": token,
    }
    if set_default or not DEFAULT_TOKEN_FILE.exists() or not profiles.get("default"):
        profiles["default"] = name
        DEFAULT_TOKEN_FILE.write_text(token.strip() + "\n", encoding="utf-8")
    save_profiles(profiles)


def load_token(token_file: str | None, profile: str | None) -> str:
    if profile:
        profiles = load_profiles()
        entry = profiles.get("bots", {}).get(profile)
        if isinstance(entry, dict) and entry.get("token"):
            return str(entry["token"]).strip()
        raise SystemExit(
            f"Profile {profile!r} not found in {DEFAULT_PROFILES_FILE.name}. "
            f"Available: {', '.join(sorted(profiles.get('bots', {}).keys())) or '(none)'}"
        )
    if token_file:
        token = Path(token_file).read_text(encoding="utf-8").strip()
        if token:
            return token
    env_token = os.environ.get("RENJU_ARENA_TOKEN", "").strip()
    if env_token:
        return env_token
    if DEFAULT_TOKEN_FILE.exists():
        token = DEFAULT_TOKEN_FILE.read_text(encoding="utf-8").strip()
        if token:
            return token
    profiles = load_profiles()
    default_name = profiles.get("default")
    if default_name:
        entry = profiles.get("bots", {}).get(default_name)
        if isinstance(entry, dict) and entry.get("token"):
            return str(entry["token"]).strip()
    raise SystemExit(
        "Missing bot token. Pass --token-file PATH, --profile NAME, set RENJU_ARENA_TOKEN, "
        f"or save your token into {DEFAULT_TOKEN_FILE.name} (ignored by git)."
    )


def http_json(
    base_url: str,
    path: str,
    method: str = "GET",
    payload: dict[str, Any] | None = None,
    timeout: float = 15.0,
) -> dict[str, Any]:
    url = base_url.rstrip("/") + path
    headers = {"User-Agent": HTTP_USER_AGENT, "Accept": "application/json"}
    body: bytes | None = None
    if payload is not None:
        body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        headers["Content-Type"] = "application/json"
    req = urllib.request.Request(url, data=body, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            raw = resp.read().decode("utf-8")
            return json.loads(raw) if raw else {}
    except urllib.error.HTTPError as exc:
        err_body = exc.read().decode("utf-8", errors="replace")
        try:
            err_json = json.loads(err_body)
            detail = err_json.get("error") or err_body
        except Exception:
            detail = err_body or str(exc)
        raise SystemExit(f"HTTP {exc.code} on {method} {path}: {detail}") from None
    except urllib.error.URLError as exc:
        raise SystemExit(f"Network error calling {url}: {exc}") from None


class GomokuEngineProcess:
    """Manages a persistent gomoku.exe --mode protocol subprocess with auto hot-reload."""

    def __init__(
        self,
        engine_path: Path | str,
        book_spec: str | None,
        no_book: bool,
        threads: int,
        tt_mb: int,
        depth: int,
        show_stats: bool,
        auto_reload: bool = True,
    ) -> None:
        self.engine_spec = str(engine_path)
        self.book_spec = book_spec
        self.no_book = no_book
        self.threads = threads
        self.tt_mb = tt_mb
        self.depth = depth
        self.show_stats = show_stats
        self.auto_reload = auto_reload

        self.proc: subprocess.Popen[str] | None = None
        self.current_time_ms: int | None = None
        self.loaded_engine_path: Path | None = None
        self.loaded_engine_mtime_ns: int | None = None
        self.loaded_book_path: Path | None = None
        self.loaded_book_mtime_ns: int | None = None
        self.applied_moves: list[tuple[int, int, int]] = []
        self._stderr_thread: threading.Thread | None = None

    def _current_engine(self) -> Path:
        return resolve_engine_path(self.engine_spec)

    def _current_book(self) -> Path | None:
        resolved = resolve_book_path(self.book_spec, self.no_book)
        if resolved is not None and not resolved.exists():
            print(f"[bridge] warning: book not found at {resolved}, running without book", flush=True)
            return None
        return resolved

    def _assets_changed(self) -> tuple[bool, str]:
        if not self.auto_reload or self.proc is None or self.proc.poll() is not None:
            return False, ""
        cur_engine = self._current_engine()
        cur_engine_mtime = file_mtime_ns(cur_engine)
        if cur_engine != self.loaded_engine_path:
            old_e = f"{self.loaded_engine_path.parent.name}/{self.loaded_engine_path.name}" if self.loaded_engine_path else "none"
            new_e = f"{cur_engine.parent.name}/{cur_engine.name}"
            return True, f"engine binary switched ({old_e} -> {new_e})"
        if cur_engine_mtime != self.loaded_engine_mtime_ns:
            return True, f"engine binary updated ({cur_engine.parent.name}/{cur_engine.name})"
        cur_book = self._current_book()
        cur_book_mtime = file_mtime_ns(cur_book)
        if cur_book != self.loaded_book_path:
            old_name = self.loaded_book_path.name if self.loaded_book_path else "none"
            new_name = cur_book.name if cur_book else "none"
            return True, f"opening book switched ({old_name} -> {new_name})"
        if cur_book_mtime != self.loaded_book_mtime_ns:
            return True, f"opening book updated ({cur_book.name if cur_book else 'none'})"
        return False, ""

    def _build_cmd(self, engine_path: Path, time_ms: int, book_path: Path | None) -> list[str]:
        cmd = [
            str(engine_path),
            "--mode",
            "protocol",
            "--rules",
            "course2025",
            "--center-first",
            "0",
            "--white-opening",
            "any",
            "--draw-rule",
            "white",
            "--depth",
            str(self.depth),
            "--eval",
            "nn",
            "--modern-search",
            "1",
            "--threads",
            str(self.threads),
            "--tt-mb",
            str(self.tt_mb),
            "--time-ms",
            str(time_ms),
            "--stats",
            "1" if self.show_stats else "0",
        ]
        if book_path is not None and book_path.exists():
            cmd.extend(["--book", str(book_path)])
        return cmd

    def _drain_stderr(self, pipe: Any) -> None:
        try:
            for line in pipe:
                text = line.strip()
                if text:
                    print(f"[engine] {text}", flush=True)
        except Exception:
            pass

    def close(self) -> None:
        if self.proc is not None:
            try:
                if self.proc.poll() is None and self.proc.stdin is not None:
                    self.proc.stdin.write("quit\n")
                    self.proc.stdin.flush()
                    self.proc.wait(timeout=2)
            except Exception:
                try:
                    self.proc.kill()
                except Exception:
                    pass
            finally:
                self.proc = None
                self.current_time_ms = None
                self.loaded_engine_path = None
                self.loaded_engine_mtime_ns = None
                self.loaded_book_path = None
                self.loaded_book_mtime_ns = None
                self.applied_moves = []

    def _ensure_started(self, time_ms: int) -> None:
        changed, reason = self._assets_changed()
        if changed:
            print(f"[bridge] hot-reload triggered: {reason}", flush=True)
            self.close()
        if self.proc is not None and self.proc.poll() is None and self.current_time_ms == time_ms:
            return
        self.close()
        engine_path = self._current_engine()
        book_path = self._current_book()
        cmd = self._build_cmd(engine_path, time_ms, book_path)
        print(
            f"[bridge] starting engine: bin={engine_path.parent.name}/{engine_path.name} "
            f"time_ms={time_ms} threads={self.threads} tt_mb={self.tt_mb} "
            f"book={book_path.name if book_path else 'none'}",
            flush=True,
        )
        self.proc = subprocess.Popen(
            cmd,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            bufsize=1,
            cwd=str(REPO_ROOT),
        )
        self.current_time_ms = time_ms
        self.loaded_engine_path = engine_path
        self.loaded_engine_mtime_ns = file_mtime_ns(engine_path)
        self.loaded_book_path = book_path
        self.loaded_book_mtime_ns = file_mtime_ns(book_path)
        self.applied_moves = []
        assert self.proc.stderr is not None
        self._stderr_thread = threading.Thread(
            target=self._drain_stderr, args=(self.proc.stderr,), daemon=True
        )
        self._stderr_thread.start()
        resp = self._send("info")
        if not resp.startswith("INFO "):
            raise RuntimeError(f"Unexpected engine info response: {resp!r}")

    def _send(self, command: str) -> str:
        if self.proc is None or self.proc.stdin is None or self.proc.stdout is None:
            raise RuntimeError("Engine process is not running")
        self.proc.stdin.write(command + "\n")
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        if not line:
            code = self.proc.poll()
            raise RuntimeError(f"Engine exited unexpectedly (code={code}) on {command!r}")
        return line.strip()

    def reset_game(self) -> None:
        changed, reason = self._assets_changed()
        if changed:
            print(f"[bridge] hot-reload between games: {reason}", flush=True)
            self.close()
            return
        if self.proc is not None and self.proc.poll() is None:
            resp = self._send("new")
            if not resp.startswith("OK "):
                self.close()
                return
            self.applied_moves = []

    def _sync_moves(self, moves: list[tuple[int, int, int]]) -> None:
        is_prefix = (
            len(moves) >= len(self.applied_moves)
            and moves[: len(self.applied_moves)] == self.applied_moves
        )
        if not is_prefix:
            resp = self._send("new")
            if not resp.startswith("OK "):
                raise RuntimeError(f"Engine reset failed: {resp!r}")
            self.applied_moves = []

        for r, c, color in moves[len(self.applied_moves) :]:
            resp = self._send(f"play {r + 1} {c + 1}")
            if not resp.startswith("OK "):
                raise RuntimeError(f"Engine rejected move ({r}, {c}, color={color}): {resp!r}")
            self.applied_moves.append((r, c, color))

    def choose_move(
        self,
        moves: list[dict[str, Any]],
        expected_color: str,
        budget_ms: int,
    ) -> tuple[int, int, int]:
        parsed_moves = [(int(m["r"]), int(m["c"]), int(m.get("color", 0))) for m in moves]
        expected_stone = 1 if expected_color == "black" else 2

        for attempt in range(2):
            self._ensure_started(budget_ms)
            try:
                self._sync_moves(parsed_moves)
                resp = self._send("genmove")
                parts = resp.split()
                if len(parts) < 4 or parts[0] != "MOVE":
                    raise RuntimeError(f"Unexpected genmove response: {resp!r}")
                side = parts[1]
                r = int(parts[2]) - 1
                c = int(parts[3]) - 1
                if side != expected_color:
                    raise RuntimeError(
                        f"Engine side mismatch: expected {expected_color}, got {side} ({resp!r})"
                    )
                self.applied_moves.append((r, c, expected_stone))
                used_budget = self.current_time_ms if self.current_time_ms is not None else budget_ms
                return r, c, used_budget
            except Exception as exc:
                print(f"[bridge] engine error on attempt {attempt + 1}: {exc}", flush=True)
                self.close()
                if attempt == 1:
                    raise
        raise RuntimeError("Unreachable")


class RenjuArenaClient:
    """Async WebSocket client for Renju Arena protocol v1."""

    def __init__(
        self,
        ws_url: str,
        token: str,
        engine: GomokuEngineProcess,
        margin_ms: int,
        reconnect_max_sec: float = 10.0,
    ) -> None:
        self.ws_url = ws_url
        self.token = token
        self.engine = engine
        self.margin_ms = margin_ms
        self.reconnect_max_sec = reconnect_max_sec
        self.engine_lock = asyncio.Lock()
        self.stats = {"win": 0, "loss": 0, "draw": 0}
        self.current_game_id: str | None = None
        self.rtt = RttTracker(maxlen=16)
        self._pending_ack: dict[str, float] = {}

    async def _handle_turn(self, ws: Any, msg: dict[str, Any]) -> None:
        game_id = str(msg["gameId"])
        color = str(msg["color"])
        ply = int(msg.get("ply", len(msg.get("moves", []))))
        time_ms = int(msg.get("timeMs", 3000))
        deadline_ms = msg.get("deadlineMs")
        moves = list(msg.get("moves", []))

        rtt_p90 = self.rtt.p90_ms()
        budget_ms = compute_engine_budget_ms(
            time_ms=time_ms,
            deadline_ms=int(deadline_ms) if deadline_ms is not None else None,
            margin_ms=self.margin_ms,
        )

        t0 = time.monotonic()
        async with self.engine_lock:
            r, c, actual_budget = await asyncio.to_thread(
                self.engine.choose_move, moves, color, budget_ms
            )
        elapsed_ms = int((time.monotonic() - t0) * 1000)

        # Do not send a stale move if match_end already arrived while thinking.
        if self.current_game_id is not None and self.current_game_id != game_id:
            print(
                f"[turn_stale] dropped move ({r},{c}) for ended game={game_id} "
                f"(active={self.current_game_id})",
                flush=True,
            )
            return

        reply = {"type": "move", "gameId": game_id, "r": r, "c": c}
        self._pending_ack[game_id] = time.monotonic()
        await ws.send(json.dumps(reply))
        dl_text = f"{deadline_ms}ms" if deadline_ms is not None else "-"
        rtt_text = f"{rtt_p90}ms" if rtt_p90 is not None else "-"
        print(
            f"[turn] game={game_id} ply={ply} color={color} move=({r},{c}) "
            f"budget={actual_budget}ms wall={elapsed_ms}ms deadline={dl_text} rtt_p90={rtt_text}",
            flush=True,
        )

    async def _run_session(self) -> None:
        async with websockets.connect(
            self.ws_url,
            ping_interval=20,
            ping_timeout=20,
            close_timeout=5,
            max_size=4 * 1024 * 1024,
            additional_headers={"User-Agent": HTTP_USER_AGENT},
        ) as ws:
            t_hello = time.monotonic()
            await ws.send(json.dumps({"type": "hello", "protocol": 1, "token": self.token}))
            hello_raw = await asyncio.wait_for(ws.recv(), timeout=10.0)
            hello_rtt = int((time.monotonic() - t_hello) * 1000)
            hello_msg = json.loads(hello_raw)
            if hello_msg.get("type") != "hello_ok":
                raise RuntimeError(f"Handshake failed: {hello_msg}")
            self.rtt.add(hello_rtt)
            bot = hello_msg.get("bot", {})
            active_engine = self.engine._current_engine()
            active_book = self.engine._current_book()
            print(
                f"[connected] bot={bot.get('name')} id={bot.get('id')} "
                f"owner={bot.get('owner')} elo={bot.get('elo')} "
                f"hello_rtt={hello_rtt}ms "
                f"bin={active_engine.parent.name}/{active_engine.name} "
                f"book={active_book.name if active_book else 'none'} "
                f"hot_reload={'on' if self.engine.auto_reload else 'off'}",
                flush=True,
            )

            turn_task: asyncio.Task[None] | None = None
            try:
                async for raw in ws:
                    msg = json.loads(raw)
                    mtype = msg.get("type")

                    if mtype == "ping":
                        await ws.send(json.dumps({"type": "pong"}))
                    elif mtype == "match_start":
                        self.current_game_id = str(msg.get("gameId", ""))
                        self._pending_ack.clear()
                        opp = msg.get("opponent") or {}
                        print(
                            f"[match_start] game={self.current_game_id} color={msg.get('color')} "
                            f"timeMs={msg.get('timeMs')} opening={len(msg.get('opening') or [])} "
                            f"vs={opp.get('name')} (elo={opp.get('elo')})",
                            flush=True,
                        )
                        async with self.engine_lock:
                            await asyncio.to_thread(self.engine.reset_game)
                    elif mtype == "turn":
                        if turn_task is not None and not turn_task.done():
                            await turn_task
                        turn_task = asyncio.create_task(self._handle_turn(ws, msg))
                    elif mtype == "match_end":
                        ended_id = str(msg.get("gameId", ""))
                        if self.current_game_id == ended_id:
                            self.current_game_id = "__ended__"
                        self._pending_ack.pop(ended_id, None)
                        if turn_task is not None and not turn_task.done():
                            try:
                                await asyncio.wait_for(turn_task, timeout=2.0)
                            except Exception:
                                pass
                        res = str(msg.get("result", ""))
                        if res in self.stats:
                            self.stats[res] += 1
                        print(
                            f"[match_end] game={ended_id} color={msg.get('yourColor')} "
                            f"result={res} winner={msg.get('winner')} "
                            f"reason={msg.get('reason')} ({msg.get('reasonText')}) | "
                            f"session W/L/D={self.stats['win']}/{self.stats['loss']}/{self.stats['draw']}",
                            flush=True,
                        )
                    elif mtype == "ack":
                        ack_gid = str(msg.get("gameId", ""))
                        sent_ts = self._pending_ack.pop(ack_gid, None)
                        if sent_ts is not None:
                            ack_rtt = int((time.monotonic() - sent_ts) * 1000)
                            self.rtt.add(ack_rtt)
                            if ack_rtt >= 1000:
                                print(
                                    f"[net_warn] high ack_rtt={ack_rtt}ms (p90={self.rtt.p90_ms()}ms)",
                                    flush=True,
                                )
                    elif mtype == "error":
                        print(f"[server_error] {msg}", flush=True)
                    else:
                        print(f"[server_msg] {msg}", flush=True)
            finally:
                if turn_task is not None and not turn_task.done():
                    turn_task.cancel()

    async def run_forever(self, once: bool = False) -> None:
        delay = 1.0
        try:
            while True:
                try:
                    await self._run_session()
                    delay = 1.0
                    print("[bridge] connection closed by server.", flush=True)
                except asyncio.CancelledError:
                    raise
                except Exception as exc:
                    print(f"[bridge] disconnected: {exc}", flush=True)
                if once:
                    break
                print(f"[bridge] reconnecting in {delay:.1f}s...", flush=True)
                await asyncio.sleep(delay)
                delay = min(self.reconnect_max_sec, delay * 2.0)
        finally:
            self.engine.close()


def format_strength(strength: dict[str, Any] | None) -> str:
    if not strength or strength.get("value") is None:
        return "未对战"
    val = float(strength["value"])
    kind = strength.get("kind")
    if kind == "reference":
        return f"{val:.1f}/10*"
    if kind == "provisional":
        return f"{val:.1f}/10?"
    return f"{val:.1f}/10"


def format_status(bot: dict[str, Any]) -> str:
    if bot.get("busy"):
        return "对局中"
    if bot.get("kind") == "remote":
        return "在线" if bot.get("online") else "离线"
    return "可调度" if bot.get("available") else "不可用"


def resolve_bot_entry(bots: list[dict[str, Any]], query: str) -> dict[str, Any]:
    q = query.strip()
    for b in bots:
        if b.get("id") == q or b.get("name") == q:
            return b
    ql = q.lower()
    exact_ci = [b for b in bots if str(b.get("name", "")).lower() == ql]
    if len(exact_ci) == 1:
        return exact_ci[0]
    partial = [b for b in bots if ql in str(b.get("name", "")).lower()]
    if len(partial) == 1:
        return partial[0]
    if len(partial) > 1:
        names = ", ".join(f"{b['name']}({b['id']})" for b in partial[:8])
        raise SystemExit(f"Ambiguous bot name {query!r}; matches: {names}")
    raise SystemExit(f"Bot not found: {query!r}. Run 'rank --all' to list registered bots.")


def cmd_rank(args: argparse.Namespace) -> int:
    state = http_json(args.base_url, "/api/state")
    board = state.get("leaderboard") or state.get("bots") or []
    local_names = set(load_profiles().get("bots", {}).keys())

    online_count = sum(1 for b in board if b.get("kind") == "remote" and b.get("online"))
    total_games = (state.get("server") or {}).get("recordedBotGames", 0)
    print(f"Renju Arena Leaderboard ({len(board)} bots | {online_count} remote online | {total_games} games)")
    print(f"{'#':>3}  {'Name':<28} {'Score':<9} {'Elo':>6}  {'W-L-D':<11} {'Win%':>5}  {'Kind':<6} {'Status'}")
    print("-" * 86)

    shown = 0
    for idx, bot in enumerate(board, start=1):
        if args.online and not (bot.get("available") or bot.get("online")):
            continue
        if not args.all and shown >= args.top:
            break
        rank = bot.get("rank") or idx
        name = str(bot.get("name", ""))
        marker = " <" if name in local_names else ""
        st = bot.get("stats") or {}
        w, l, d = int(st.get("wins", 0)), int(st.get("losses", 0)), int(st.get("draws", 0))
        g = int(st.get("games", w + l + d))
        win_pct = f"{(w / g * 100):.0f}%" if g > 0 else "-"
        elo = float(st.get("elo", 1500.0))
        kind = {"local": "本机", "source": "源码", "remote": "协议"}.get(bot.get("kind", ""), str(bot.get("kind", "")))
        display_name = (name[:25] + "...") if len(name) > 28 else name
        print(
            f"{rank:>3}  {display_name:<28} {format_strength(bot.get('strength')):<9} "
            f"{elo:>6.1f}  {f'{w}-{l}-{d}':<11} {win_pct:>5}  {kind:<6} {format_status(bot)}{marker}"
        )
        shown += 1

    # Always show local bots even if outside --top
    if not args.all and local_names:
        top_names = {b.get("name") for b in board[: args.top]}
        extra = [b for b in board if b.get("name") in local_names and b.get("name") not in top_names]
        if extra:
            print("-" * 86)
            for bot in extra:
                st = bot.get("stats") or {}
                w, l, d = int(st.get("wins", 0)), int(st.get("losses", 0)), int(st.get("draws", 0))
                g = int(st.get("games", w + l + d))
                win_pct = f"{(w / g * 100):.0f}%" if g > 0 else "-"
                print(
                    f"{bot.get('rank', '-'):>3}  {bot.get('name', ''):<28} "
                    f"{format_strength(bot.get('strength')):<9} {float(st.get('elo', 1500.0)):>6.1f}  "
                    f"{f'{w}-{l}-{d}':<11} {win_pct:>5}  {'协议':<6} {format_status(bot)} <"
                )
    print("(* = 固定参考基准, ? = 暂定评分, < = 本地已保存令牌)")
    return 0


def cmd_register(args: argparse.Namespace) -> int:
    payload = {
        "name": args.name.strip(),
        "owner": args.owner.strip(),
        "description": args.desc.strip(),
    }
    if not payload["name"]:
        raise SystemExit("Program --name cannot be empty.")
    data = http_json(args.base_url, "/api/bots", method="POST", payload=payload)
    bot = data.get("bot") or {}
    token = str(data.get("token") or "")
    if not token:
        raise SystemExit(f"Registration succeeded but no token returned: {data}")
    save_bot_credential(
        name=str(bot.get("name") or payload["name"]),
        token=token,
        bot_id=bot.get("id"),
        owner=bot.get("owner") or payload["owner"],
        set_default=args.set_default,
    )
    print(f"[registered] name={bot.get('name')} id={bot.get('id')} owner={bot.get('owner')}")
    print(f"[saved] credential stored in {DEFAULT_PROFILES_FILE.name} (git-ignored).")
    if args.set_default or load_profiles().get("default") == bot.get("name"):
        print(f"[saved] set as default bot in {DEFAULT_TOKEN_FILE.name}.")
    print("Token is saved locally and not echoed to stdout (use --show-token if you need to copy it).")
    if args.show_token:
        print(f"TOKEN: {token}")
    return 0


def cmd_match(args: argparse.Namespace) -> int:
    state = http_json(args.base_url, "/api/state")
    bots = state.get("bots") or state.get("leaderboard") or []

    me_query = args.me
    if not me_query:
        me_query = load_profiles().get("default")
    if not me_query:
        online_remotes = [b for b in bots if b.get("kind") == "remote" and b.get("online")]
        if len(online_remotes) == 1:
            me_query = str(online_remotes[0]["name"])
        else:
            raise SystemExit("Please specify --me <bot_name> or set a default profile first.")

    me_bot = resolve_bot_entry(bots, me_query)
    opp_bot = resolve_bot_entry(bots, args.opponent)
    if me_bot["id"] == opp_bot["id"]:
        raise SystemExit("Cannot match a bot against itself.")

    if me_bot.get("kind") == "remote" and not me_bot.get("online"):
        print(
            f"[warning] {me_bot['name']} appears OFFLINE on server! "
            "Start 'arena.ps1 run' in another terminal first.",
            flush=True,
        )

    payload = {
        "blackId": me_bot["id"],
        "whiteId": opp_bot["id"],
        "games": int(args.games),
        "timeMs": int(args.time_ms),
        "openingMode": args.opening,
        "createdBy": str(me_bot.get("owner") or ""),
    }
    resp = http_json(args.base_url, "/api/matches", method="POST", payload=payload)
    match = resp.get("match") or {}
    match_id = match.get("id")
    print(
        f"[match_created] id={match_id} {me_bot['name']} vs {opp_bot['name']} | "
        f"{args.games} games | {args.time_ms}ms | opening={args.opening}"
    )
    print(f"Live board: {args.base_url.rstrip('/')}/#arena")

    if not args.wait or not match_id:
        return 0

    last_line = ""
    while True:
        time.sleep(5)
        st = http_json(args.base_url, "/api/state")
        matches = st.get("matches") or []
        cur = next((m for m in matches if m.get("id") == match_id), None)
        if cur is None:
            print(f"[wait] match {match_id} not found in /api/state")
            return 1
        ps = cur.get("participantScore") or {}
        first = int(ps.get("first", 0))
        second = int(ps.get("second", 0))
        draw = int(ps.get("draw", 0))
        status = cur.get("status")
        cur_game = cur.get("currentGame", 0)
        line = f"[progress] {me_bot['name']} {first} : {second} {opp_bot['name']} (draw {draw}) | game {cur_game}/{args.games} | status={status}"
        if line != last_line:
            print(line, flush=True)
            last_line = line
        if status not in ("queued", "running"):
            results = cur.get("results") or []
            for idx, r in enumerate(results, start=1):
                print(
                    f"  #{idx} B={r.get('blackName')} vs W={r.get('whiteName')} -> "
                    f"winner={r.get('winner')} ({r.get('reason')})"
                )
            lb = st.get("leaderboard") or []
            updated_me = next((b for b in lb if b.get("id") == me_bot["id"]), None)
            if updated_me:
                ust = updated_me.get("stats") or {}
                print(
                    f"[updated_rank] #{updated_me.get('rank')} {updated_me.get('name')} | "
                    f"score={format_strength(updated_me.get('strength'))} | "
                    f"elo={float(ust.get('elo', 1500.0)):.1f} | "
                    f"W-L-D={ust.get('wins')}-{ust.get('losses')}-{ust.get('draws')}"
                )
            return 0


def cmd_run(args: argparse.Namespace) -> int:
    token = load_token(args.token_file, args.profile)
    engine_path = resolve_engine_path(args.engine)
    if not engine_path.exists():
        raise SystemExit(f"Engine binary not found: {engine_path}")

    engine = GomokuEngineProcess(
        engine_path=args.engine,
        book_spec=args.book,
        no_book=args.no_book,
        threads=args.threads,
        tt_mb=args.tt_mb,
        depth=args.depth,
        show_stats=not args.quiet_stats,
        auto_reload=not args.no_auto_reload,
    )
    client = RenjuArenaClient(
        ws_url=args.url,
        token=token,
        engine=engine,
        margin_ms=args.margin_ms,
    )
    try:
        asyncio.run(client.run_forever(once=args.once))
    except KeyboardInterrupt:
        print("[bridge] stopped by user.", flush=True)
    return 0


def add_run_arguments(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--url", default=DEFAULT_WS_URL, help=f"WebSocket URL (default: {DEFAULT_WS_URL})")
    parser.add_argument("--profile", help=f"Bot profile name in {DEFAULT_PROFILES_FILE.name}")
    parser.add_argument("--token-file", help="File containing the rnj_... bot token")
    parser.add_argument(
        "--engine",
        default="auto",
        help="Engine binary: 'auto' (newest among build-avx512-pgo/build-avx512/build) or path",
    )
    parser.add_argument(
        "--book",
        default="auto",
        help="Opening book: 'auto' (newest data/books/*.gbook), filename/path, or 'none'",
    )
    parser.add_argument("--no-book", action="store_true", help="Disable external opening book")
    parser.add_argument("--threads", type=int, default=4, help="Engine search threads (default: 4)")
    parser.add_argument("--tt-mb", type=int, default=64, help="Transposition table MB (default: 64)")
    parser.add_argument("--depth", type=int, default=32, help="Max search depth (default: 32)")
    parser.add_argument("--margin-ms", type=int, default=100, help="Fixed local stop margin in ms (default: 100)")
    parser.add_argument("--quiet-stats", action="store_true", help="Disable per-move engine stderr stats")
    parser.add_argument("--no-auto-reload", action="store_true", help="Disable auto hot-reload of engine/book")
    parser.add_argument("--once", action="store_true", help="Exit after one session without reconnecting")


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="renju_arena_ws.py",
        description="Renju Arena WebSocket bridge & CLI helper for gomoku.exe",
    )
    parser.add_argument("--base-url", default=DEFAULT_BASE_URL, help=f"Arena HTTP base URL (default: {DEFAULT_BASE_URL})")
    sub = parser.add_subparsers(dest="command")

    p_run = sub.add_parser("run", help="Connect local engine to Renju Arena (default)")
    add_run_arguments(p_run)

    p_rank = sub.add_parser("rank", help="Show current Renju Arena leaderboard")
    p_rank.add_argument("--top", type=int, default=15, help="Number of top rows to display (default: 15)")
    p_rank.add_argument("--all", action="store_true", help="Show all registered bots")
    p_rank.add_argument("--online", action="store_true", help="Show only online/available bots")

    p_reg = sub.add_parser("register", help="Register a new remote protocol bot and save its token locally")
    p_reg.add_argument("--name", required=True, help="Bot display name")
    p_reg.add_argument("--owner", required=True, help="Owner display name")
    p_reg.add_argument("--desc", default="", help="Short description (<= 40 chars recommended)")
    p_reg.add_argument("--set-default", action="store_true", help="Set as default bot in .arena.token")
    p_reg.add_argument("--show-token", action="store_true", help="Print the one-time token to stdout")

    p_match = sub.add_parser("match", help="Start a swapped-color series match on Renju Arena")
    p_match.add_argument("opponent", help="Opponent bot name or ID (e.g. FusionRelease, chh_Gen9)")
    p_match.add_argument("--me", help="Your bot name or ID (default: current default profile)")
    p_match.add_argument("--games", type=int, choices=(2, 6, 20), default=6, help="Number of games (2/6/20)")
    p_match.add_argument(
        "--time-ms", type=int, choices=(500, 1000, 2000, 3000), default=1000, help="Per-move budget in ms"
    )
    p_match.add_argument(
        "--opening", choices=("suite", "empty"), default="suite", help="Opening mode: suite or empty"
    )
    p_match.add_argument("--wait", action="store_true", help="Wait and print progress until the series ends")

    return parser


def main(argv: list[str] | None = None) -> int:
    raw_argv = list(sys.argv[1:] if argv is None else argv)
    known_cmds = {"run", "rank", "register", "match", "-h", "--help"}
    # Backward compatibility: default to 'run' when no subcommand is given.
    if not raw_argv or raw_argv[0] not in known_cmds:
        # Handle optional global --base-url before implicit 'run'
        if not raw_argv or (raw_argv[0].startswith("-") and raw_argv[0] != "--base-url"):
            raw_argv = ["run", *raw_argv]

    parser = build_parser()
    args = parser.parse_args(raw_argv)
    if args.command == "rank":
        return cmd_rank(args)
    if args.command == "register":
        return cmd_register(args)
    if args.command == "match":
        return cmd_match(args)
    return cmd_run(args)


if __name__ == "__main__":
    raise SystemExit(main())
