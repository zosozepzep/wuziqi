"""Deterministic BOARD-protocol peer used by adapter tests."""
import sys
import time

fault = sys.argv[1] if len(sys.argv) > 1 else "none"
size = 5
while True:
    line = sys.stdin.readline()
    if not line:
        break
    line = line.strip()
    if line == "END":
        break
    if line == "ABOUT":
        print('name="Fake Yixin"', flush=True)
    elif line.startswith("START "):
        size = int(line.split()[1])
        print("MESSAGE ready", flush=True)
        print("OK", flush=True)
    elif line == "BOARD":
        occupied = set()
        for item in sys.stdin:
            if item.strip() == "DONE":
                break
            x, y, who = map(int, item.split(","))
            occupied.add((x, y))
        if fault == "crash":
            sys.exit(1)
        if fault == "chatter":
            while True:
                print("MESSAGE thinking", flush=True)
                time.sleep(0.01)
        point = next((x, y) for y in range(size) for x in range(size) if (x, y) not in occupied)
        print("MESSAGE Depth: 4-6 | Time: 12ms | Node: 3m", flush=True)
        print("MESSAGE Speed: 100 | Evaluation: -17", flush=True)
        print(f"{size if fault == 'illegal' else point[0]},{point[1]}", flush=True)
        print("MESSAGE Bestline: [A1] [B2]", flush=True)
