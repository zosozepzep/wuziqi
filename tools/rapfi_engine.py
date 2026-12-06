"""Rapfi adapter. Rapfi speaks the Piskvork protocol with the Yixin-Board
extensions (BOARD, YXBOARD, YXSHOWFORBID), so position import and move
exchange are inherited from the Yixin adapter. Differences: Gomocup rule
numbers (0 freestyle, 1 standard, 4 renju), option names, and message format.
The engine stays external to the C program.
"""
import re

from yixin_engine import YixinEngine


class RapfiEngine(YixinEngine):
    @staticmethod
    def settings(config, options=None):
        options = options or {}
        if config["time_ms"] <= 0 or config.get("nodes", 0):
            raise ValueError("Rapfi matches require a positive time budget and nodes=0")
        settings = {
            "rule": {"freestyle": 0, "exact-five": 1, "course2025": 4}[config["rules"]],
            "timeout_turn": config["time_ms"], "timeout_match": 1000000,
            "time_left": 1000000, "thread_num": 1,
        }
        if config.get("draw_white_wins"):
            settings["draw_result"] = 2
        allowed = {"thread_num", "max_node", "max_depth", "caution_factor", "strength"}
        if set(options) - allowed:
            raise ValueError("unsupported Rapfi option")
        if any(type(value) is not int or value < 0 for value in options.values()):
            raise ValueError("Rapfi options must be non-negative integers")
        settings.update(options)
        return settings

    @staticmethod
    def parse_message(line, stats):
        # Counts of a thousand and more are abbreviated: "Node 23K", "Node 1.5M".
        match = re.search(r"Speed \S+ \| Depth (\d+)-(\d+) \| Eval (\S+) \| Node ([\d.]+)([KMG]?) \| Time (\d+)ms", line)
        if match:
            nodes = round(float(match[4]) * {"": 1, "K": 1e3, "M": 1e6, "G": 1e9}[match[5]])
            stats.update(depth=int(match[1]), selective_depth=int(match[2]), score=match[3],
                         nodes=nodes, elapsed_ms=int(match[6]))
