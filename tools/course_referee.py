"""Independent course2025 referee: simulate extensions and inspect stone runs.

Unlike the C implementation's fixed windows/bit masks, this oracle uses
immutable coordinate sets and actual hypothetical placements. It never calls
the engine. Rules follow the historical PDFs cited in docs/COURSE_REFERENCE.md.
"""
DIRECTIONS = ((0, 1), (1, 0), (1, 1), (1, -1))
FOULS = ("none", "overline", "double_four", "double_three")


def options(value=None):
    if value is not None and not isinstance(value, dict):
        raise ValueError("rules_options must be an object")
    result = {"center_first": True, "white_opening": "any"}
    if value:
        if set(value) - set(result):
            raise ValueError("unknown course rule option")
        result.update(value)
    if type(result["center_first"]) is not bool or result["white_opening"] not in ("any", "upper", "lower"):
        raise ValueError("invalid course opening option")
    return result


def shifted(point, direction, distance):
    return (point[0] + distance * direction[0], point[1] + distance * direction[1])


class CourseReferee:
    def __init__(self, board):
        self.size = len(board)
        if self.size != 15 or any(len(row) != self.size for row in board):
            raise ValueError("course2025 requires a 15x15 board")
        if any(type(cell) is not int or cell not in (0, 1, 2) for row in board for cell in row):
            raise ValueError("invalid board cell")
        self.black = frozenset((r, c) for r, row in enumerate(board) for c, cell in enumerate(row) if cell == 1)
        self.white = frozenset((r, c) for r, row in enumerate(board) for c, cell in enumerate(row) if cell == 2)
        # Local to this board query: recursion cannot leak across white changes.
        self.cache = {}

    def inside(self, point):
        return 0 <= point[0] < self.size and 0 <= point[1] < self.size

    def empty(self, black, point):
        return self.inside(point) and point not in black and point not in self.white

    @staticmethod
    def run(stones, point, direction):
        if point not in stones:
            return frozenset()
        cells = {point}
        for sign in (-1, 1):
            distance = sign
            while shifted(point, direction, distance) in stones:
                cells.add(shifted(point, direction, distance))
                distance += sign
        return frozenset(cells)

    def _fours(self, black, point):
        found = set()
        for direction in DIRECTIONS:
            for distance in range(-4, 5):
                end = shifted(point, direction, distance)
                if not self.empty(black, end):
                    continue
                chain = self.run(black | {end}, end, direction)
                if len(chain) == 5 and point in chain:
                    found.add(chain - {end})
        return found

    def _threes(self, black, point):
        candidates = {}
        for direction in DIRECTIONS:
            for distance in range(-3, 4):
                extension = shifted(point, direction, distance)
                if not self.empty(black, extension):
                    continue
                added = black | {extension}
                chain = self.run(added, extension, direction)
                if len(chain) != 4 or point not in chain:
                    continue
                # Determine the ends by stepping from the extension through
                # the actual run, rather than matching a four-cell template.
                ends = []
                for sign in (-1, 1):
                    step = sign
                    while shifted(extension, direction, step) in chain:
                        step += sign
                    ends.append(shifted(extension, direction, step))
                if all(self.empty(added, end) and len(self.run(added | {end}, end, direction)) == 5 for end in ends):
                    candidates.setdefault(chain - {extension}, []).append(extension)
        return candidates

    def _foul(self, black, point):
        key = (black, point)
        if key in self.cache:
            return self.cache[key]
        lengths = [len(self.run(black, point, d)) for d in DIRECTIONS]
        if 5 in lengths:
            result = "none"
        elif max(lengths) > 5:
            result = "overline"
        elif len(self._fours(black, point)) >= 2:
            result = "double_four"
        else:
            candidates = self._threes(black, point)
            real = 0
            if len(candidates) >= 2:
                for extensions in candidates.values():
                    if any(self._foul(black | {extension}, extension) == "none" for extension in extensions):
                        real += 1
                        if real == 2:
                            break
            result = "double_three" if real >= 2 else "none"
        self.cache[key] = result
        return result

    def foul(self, point):
        point = tuple(point)
        return self._foul(self.black, point) if point in self.black else "none"

    def after(self, point, side):
        point = tuple(point)
        stones = self.black if side == 1 else self.white
        if point not in stones:
            raise ValueError("last move is not occupied by that side")
        lengths = [len(self.run(stones, point, d)) for d in DIRECTIONS]
        if 5 in lengths or (side == 2 and max(lengths) >= 5):
            return ("black_win" if side == 1 else "white_win"), "five"
        foul = self.foul(point) if side == 1 else "none"
        if foul != "none":
            return "white_win", foul
        if len(self.black) + len(self.white) == self.size ** 2:
            return "draw", "full_board"
        return "ongoing", "none"

    def playable(self, point, side, config):
        point = tuple(point)
        if side not in (1, 2) or not self.empty(self.black, point):
            return False
        count = len(self.black) + len(self.white)
        center = self.size // 2
        if config["center_first"] and count == 0 and (side != 1 or point != (center, center)):
            return False
        if count == 1 and side == 2:
            if config["white_opening"] == "upper" and point[0] <= center:
                return False
            if config["white_opening"] == "lower" and point[0] >= center:
                return False
        return True

    def legal(self, point, side, config):
        point = tuple(point)
        return self.playable(point, side, config) and (side == 2 or self._foul(self.black | {point}, point) == "none")

    def winning_points(self, side, config):
        stones = self.black if side == 1 else self.white
        result = []
        for row in range(self.size):
            for col in range(self.size):
                point = (row, col)
                if not self.playable(point, side, config):
                    continue
                lengths = [len(self.run(stones | {point}, point, d)) for d in DIRECTIONS]
                # Exact five has priority over fouls; no recursive legality
                # question remains for a black point which wins immediately.
                if 5 in lengths or (side == 2 and max(lengths) > 5):
                    result.append(point)
        return result
