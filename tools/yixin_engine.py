"""Yixin 2017 BOARD protocol adapter; engine stays external to the C program.

The published Yixin-Board GUI documents these INFO keys and relative colors:
https://github.com/accreator/Yixin-Board/blob/master/main.c
Yixin's rule numbers differ from the generic Gomocup rule bitmask.
"""
import re
import time

from engine_process import Engine, EngineError
from game_record import Position


class YixinEngine:
    @staticmethod
    def settings(config, options=None):
        options = options or {}
        settings = {
            "rule": {"freestyle": 0, "exact-five": 1, "course2025": 2}[config["rules"]],
            # INT_MAX causes premature stops in this old engine. Refresh a
            # finite, ample match allowance each turn; turn limit still applies.
            "timeout_turn": config["time_ms"], "timeout_match": 1000000,
            "time_left": 1000000, "max_depth": 100, "max_node": 1000000000,
            "thread_num": 1, "hash_size": 1 << 19, "pondering": 0,
            "show_detail": 1, "usedatabase": 0,
        }
        if config["time_ms"] <= 0 or config.get("nodes", 0):
            raise ValueError("Yixin matches require a positive time budget and nodes=0")
        allowed = {"thread_num", "hash_size", "max_depth", "max_node"}
        if set(options) - allowed:
            raise ValueError("unsupported Yixin option")
        settings.update(options)
        if any(type(v) is not int or v <= 0 for k, v in settings.items() if k in allowed):
            raise ValueError("Yixin resource options must be positive integers")
        return settings

    def __init__(self, command, cwd, config, options=None):
        self.position = Position(config["size"], config["rules"], config.get("rules_options"))
        self.timeout_ms = config.get("hard_timeout_ms", config["time_ms"] + 1000)
        self.options = self.settings(config, options)
        self.transport = Engine(command, cwd, self.timeout_ms, shutdown_command="END")
        self.logs = self.transport.logs
        self.last_stats = {}
        self.identity = None

    @property
    def peak_rss_bytes(self):
        return self.transport.peak_rss_bytes

    def _exchange(self, command, accept, timeout_ms=None):
        started = time.perf_counter()
        deadline = started + (self.timeout_ms if timeout_ms is None else timeout_ms) / 1000
        self.transport.send(command)
        while True:
            remaining = (deadline - time.perf_counter()) * 1000
            if remaining <= 0:
                raise EngineError("timeout", "Yixin response deadline exceeded")
            line = self.transport.receive(remaining)
            if accept(line):
                return line, (time.perf_counter() - started) * 1000
            if line.startswith(("MESSAGE ", "DEBUG ")):
                self.logs.append(line)
                match = re.search(r"DETAIL DEPTH:(\d+)-(\d+) VAL:([+-]?\d+) TIME:(\d+)ms NODE:(\d+)m", line)
                if match:
                    depth, selective, score, elapsed, millions = map(int, match.groups())
                    self.last_stats.update(depth=depth, selective_depth=selective, score=score,
                                           elapsed_ms=elapsed, nodes_millions=millions)
                match = re.search(r"Depth: (\d+)-(\d+) \| Time: (\d+)ms \| Node: (\d+)m", line)
                if match:
                    depth, selective, elapsed, millions = map(int, match.groups())
                    self.last_stats.update(depth=depth, selective_depth=selective,
                                           elapsed_ms=elapsed, nodes_millions=millions)
                match = re.search(r"Evaluation: ([+-]?\d+)", line)
                if match:
                    self.last_stats["score"] = int(match[1])
                if line.startswith("MESSAGE Bestline: "):
                    self.last_stats["bestline"] = line.removeprefix("MESSAGE Bestline: ").strip()
                continue
            raise EngineError("protocol_error", f"unexpected Yixin response: {line}")

    def detect(self):
        self.identity, _ = self._exchange("ABOUT", lambda s: s.startswith('name="'), 5000)
        self._exchange(f"START {self.position.size}", lambda s: s == "OK", 5000)
        settings = "\n".join(f"INFO {k} {v}" for k, v in self.options.items())
        # ABOUT is an ordered barrier for INFO commands, which have no reply.
        self._exchange(settings + "\nABOUT", lambda s: s.startswith('name="'), 5000)
        self.logs.append("adapter options " + str(self.options))
        return self.identity

    def board_command(self, verb="BOARD"):
        lines = [verb]
        # Preserve history order. Protocol colors are relative to the next mover.
        for index, (row, col) in enumerate(self.position.moves):
            who = 1 if index % 2 == len(self.position.moves) % 2 else 2
            lines.append(f"{col},{row},{who}")
        return "\n".join(lines + ["DONE"])

    def request(self, command, timeout_ms=None):
        fields = command.split()
        if fields[0] == "play":
            row, col = int(fields[1]) - 1, int(fields[2]) - 1
            side = self.position.side_name
            self.position.play(row, col)
            return f"OK {side} {row+1} {col+1} {self.position.result}", 0
        if command != "genmove":
            raise EngineError("protocol_error", f"unsupported adapter command: {command}")
        self.last_stats = {}
        started = time.perf_counter()
        budget = self.timeout_ms if timeout_ms is None else timeout_ms
        # Match the official GUI's START + BOARD position-import sequence.
        self._exchange(f"START {self.position.size}", lambda s: s == "OK", budget)
        line, _ = self._exchange(f"INFO time_left {self.options['time_left']}\n" + self.board_command(),
            lambda s: re.fullmatch(r"\d+\s*,\s*\d+", s) is not None,
            budget - (time.perf_counter() - started) * 1000)
        elapsed = (time.perf_counter() - started) * 1000
        col, row = map(int, line.split(","))
        side = self.position.side_name
        try:
            self.position.play(row, col)
        except ValueError as exc:
            raise EngineError("illegal_move", str(exc)) from exc
        return f"MOVE {side} {row+1} {col+1} {self.position.result}", elapsed

    def stats(self):
        # Some builds print the final diagnostics after the coordinate response.
        self._exchange("ABOUT", lambda s: s.startswith('name="'))
        return dict(self.last_stats)

    def close(self):
        self.transport.close()
