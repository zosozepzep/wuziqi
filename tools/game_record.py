"""Independent placement-game referee and versioned game-record validation."""
import hashlib
import json
from course_referee import CourseReferee, options as course_options


def normalize_options(rules, value=None):
    if rules == "course2025":
        return course_options(value)
    if value not in (None, {}):
        raise ValueError("opening options only apply to course2025")
    return {}


class Position:
    def __init__(self, size=15, rules="freestyle", rules_options=None):
        if type(size) is not int or not 5 <= size <= 19:
            raise ValueError("size must be in 5..19")
        if rules not in ("freestyle", "exact-five", "course2025"):
            raise ValueError("unsupported rules")
        if rules == "course2025" and size != 15:
            raise ValueError("course2025 requires size 15")
        self.size, self.rules = size, rules
        self.rules_options = normalize_options(rules, rules_options)
        self.board = [[0] * size for _ in range(size)]
        self.moves, self.side, self.result = [], 1, "ongoing"
        self.board_reason = "none"

    @property
    def side_name(self):
        return "black" if self.side == 1 else "white"

    def is_legal(self, row, col):
        if self.result != "ongoing" or type(row) is not int or type(col) is not int or not (0 <= row < self.size and 0 <= col < self.size):
            return False
        if self.rules == "course2025":
            return CourseReferee(self.board).legal((row, col), self.side, self.rules_options)
        return not self.board[row][col]

    def has_legal_move(self):
        return any(self.is_legal(r, c) for r in range(self.size) for c in range(self.size))

    def play(self, row, col):
        if self.result != "ongoing":
            raise ValueError("game already ended")
        if type(row) is not int or type(col) is not int or not (0 <= row < self.size and 0 <= col < self.size):
            raise ValueError("coordinate out of range")
        if self.board[row][col]:
            raise ValueError("occupied point")
        side = self.side
        if self.rules == "course2025" and not CourseReferee(self.board).playable((row, col), side, self.rules_options):
            raise ValueError("opening restriction")
        self.board[row][col] = side
        self.moves.append([row, col])
        if self.rules == "course2025":
            self.result, self.board_reason = CourseReferee(self.board).after((row, col), side)
            self.side = 3 - side
            return self.result
        for dr, dc in ((0, 1), (1, 0), (1, 1), (1, -1)):
            count = 1
            for sign in (-1, 1):
                r, c = row + sign * dr, col + sign * dc
                while 0 <= r < self.size and 0 <= c < self.size and self.board[r][c] == side:
                    count += 1
                    r, c = r + sign * dr, c + sign * dc
            if count == 5 or (count > 5 and self.rules == "freestyle"):
                self.result = "black_win" if side == 1 else "white_win"
        if self.result == "ongoing" and len(self.moves) == self.size * self.size:
            self.result = "draw"
        self.side = 3 - side
        return self.result

    def digest(self):
        payload = [self.size, self.rules, self.side, self.board]
        if self.rules == "course2025":
            payload += [1, self.rules_options]
        return hashlib.sha256(json.dumps(payload, separators=(",", ":")).encode()).hexdigest()


def load_openings(path, size, rules, rules_options=None):
    data = json.loads(path.read_text(encoding="utf-8"))
    if data.get("schema_version") != 1 or data.get("size") != size or data.get("rules") != rules:
        raise ValueError("opening schema, board size or rules do not match")
    if rules == "course2025" and (data.get("rules_version") != 1 or "rules_options" not in data):
        raise ValueError("course opening rule version/options required")
    if normalize_options(rules, data.get("rules_options")) != normalize_options(rules, rules_options):
        raise ValueError("opening rule options do not match")
    openings = data["openings"]
    if not openings or len({o["id"] for o in openings}) != len(openings):
        raise ValueError("opening ids must be nonempty and unique")
    for opening in openings:
        position = Position(size, rules, rules_options)
        if not opening.get("family"):
            raise ValueError("opening family required")
        for move in opening["moves"]:
            position.play(*move)
        if position.result != "ongoing":
            raise ValueError("opening must not already end the game")
    return openings


def validate_record(record):
    if record.get("schema_version") != 1:
        raise ValueError("unknown record schema")
    if record["rules"] == "course2025" and (record.get("rules_version") != 1 or "rules_options" not in record):
        raise ValueError("course record rule version/options required")
    position = Position(record["size"], record["rules"], record.get("rules_options"))
    for entry in record["moves"]:
        if entry["side"] != position.side_name:
            raise ValueError("incorrect move order")
        position.play(entry["row"], entry["col"])
    if record["position_sha256"] != position.digest() or record["board_result"] != position.result:
        raise ValueError("record final position/result mismatch")
    if position.rules == "course2025" and record.get("board_reason") != position.board_reason:
        raise ValueError("record adjudication reason mismatch")
    result, reason = record["result"], record["termination"]
    if reason == "normal":
        if position.rules == "course2025" and position.board_reason in ("overline", "double_four", "double_three"):
            raise ValueError("forbidden move cannot be a normal training game")
        drawn = record["white"] + "_win" if record.get("draw_white_wins") else "draw"
        expected = drawn if position.result == "draw" else (
            record["black"] + "_win" if position.result == "black_win" else
            record["white"] + "_win" if position.result == "white_win" else None)
        if expected != result or not record["trainable"]:
            raise ValueError("normal game outcome mismatch")
    elif reason == "forbidden_move":
        if (position.rules != "course2025" or position.board_reason not in ("overline", "double_three", "double_four")
                or record.get("failed_engine") != record["black"] or result != record["white"] + "_win" or record["trainable"]):
            raise ValueError("forbidden move adjudication mismatch")
    elif reason == "no_legal_move":
        winner = record["white"] if position.side == 1 else record["black"]
        if position.result != "ongoing" or position.has_legal_move() or result != winner + "_win" or record["trainable"]:
            raise ValueError("no-legal-move adjudication mismatch")
    elif reason == "resign":
        loser = record["black"] if position.side == 1 else record["white"]
        winner = record["white"] if position.side == 1 else record["black"]
        if (position.result != "ongoing" or record.get("resigned_engine") != loser
                or result != winner + "_win" or record["trainable"]):
            raise ValueError("resign adjudication mismatch")
    elif record["trainable"] or result not in ("a_win", "b_win", "incomplete"):
        raise ValueError("abnormal game mislabeled")
    return position
