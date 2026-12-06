"""The C inference must equal the numpy reference bit for bit.

usage: test_nn_parity.py PROBE_EXECUTABLE WEIGHTS_NPZ
"""
import os
import random
import subprocess
import sys

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from training import intref


def positions():
    rng = random.Random(20261206)
    for size, count in ((15, 260), (9, 20), (19, 20)):
        for index in range(count):
            cells = [(row, col) for row in range(size) for col in range(size)]
            rng.shuffle(cells)
            moves = cells[:size * size * index // (count - 1)]
            yield size, rng.choice((1, 2)), moves


def main():
    probe, weights = sys.argv[1], intref.load(sys.argv[2])
    cases = list(positions())
    text = "".join(f"{size} {side} {len(moves)} " + " ".join(f"{r} {c}" for r, c in moves) + "\n"
                   for size, side, moves in cases)
    done = subprocess.run([probe], input=text, capture_output=True, text=True, timeout=120)
    if done.returncode:
        sys.exit(f"probe failed: {done.stderr}")
    lines = done.stdout.splitlines()
    if len(lines) != len(cases):
        sys.exit(f"expected {len(cases)} lines, got {len(lines)}")
    for number, ((size, side, moves), line) in enumerate(zip(cases, lines)):
        board = np.zeros((size, size), dtype=np.uint8)
        for index, (row, col) in enumerate(moves):
            board[row, col] = 1 + index % 2
        values = list(map(int, line.split()))
        expected = intref.evaluate(weights, board, side)
        if tuple(values[:2]) != expected:
            sys.exit(f"position {number}: value {values[:2]} != reference {expected}")
        reference = intref.policy(weights, board, side).reshape(-1).tolist()
        if values[2:] != reference:
            sys.exit(f"position {number}: move scores differ")
    print(f"{len(cases)} positions match")


if __name__ == "__main__":
    main()
