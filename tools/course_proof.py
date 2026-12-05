"""Independently check a course VCF PV, enumerating every legal defender reply."""
from course_referee import CourseReferee, options


def verify(case, line):
    board = [[0] * 15 for _ in range(15)]
    for name, side in (("black", 1), ("white", 2)):
        for row, col in case[name]:
            board[row][col] = side
    attacker = 1 if case["side"] == "black" else 2
    defender = 3 - attacker
    config = options(case.get("rules_options"))
    winner = "black_win" if attacker == 1 else "white_win"
    defenses = 0
    if not line or len(line) % 2 != 1:
        raise ValueError("VCF line must have odd positive length")
    for ply in range(0, len(line), 2):
        move = tuple(line[ply])
        if not CourseReferee(board).legal(move, attacker, config):
            raise ValueError("illegal VCF attack")
        board[move[0]][move[1]] = attacker
        referee = CourseReferee(board)
        result, _ = referee.after(move, attacker)
        if ply == len(line) - 1:
            if result != winner:
                raise ValueError("VCF final move does not win")
            return defenses
        if result != "ongoing" or not referee.winning_points(attacker, config):
            raise ValueError("VCF attack does not force a defense")
        chosen = tuple(line[ply + 1])
        if not referee.legal(chosen, defender, config):
            raise ValueError("illegal VCF representative defense")
        for row in range(15):
            for col in range(15):
                defense = (row, col)
                if not referee.legal(defense, defender, config):
                    continue
                defenses += 1
                branch = [cells[:] for cells in board]
                branch[row][col] = defender
                after = CourseReferee(branch)
                result, _ = after.after(defense, defender)
                if result != "ongoing":
                    raise ValueError("defender can end the game before the claimed win")
                if defense != chosen and not after.winning_points(attacker, config):
                    raise ValueError("a non-PV defense escapes the attack")
        board[chosen[0]][chosen[1]] = defender
    raise ValueError("VCF line did not terminate")
