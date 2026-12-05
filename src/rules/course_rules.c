#include "gomoku/course_rules.h"

/* Definitions: reference/Homework_final.pdf pp. 6-8 and
 * forbiddenMoveRules.pdf pp. 9, 11-14 (see docs/COURSE_REFERENCE.md).
 * Enumerate stone sets instead of counting directions: two fours can share
 * a direction, and the two winning ends of one open four count only once. */
static const int directions[4][2] = {{0, 1}, {1, 0}, {1, 1}, {1, -1}};

static Move point_at(Move origin, int direction, int distance)
{
    Move point = {origin.row + directions[direction][0] * distance,
                  origin.col + directions[direction][1] * distance};
    return point;
}

static int empty_at(const Board *board, Move point)
{
    return board_contains(board, point) && board_at(board, point) == STONE_EMPTY;
}

static int line_length(const Board *board, Move origin, int direction)
{
    Stone side = board_at(board, origin);
    int count = 1, sign;
    for (sign = -1; sign <= 1; sign += 2) {
        int distance = sign;
        Move point = point_at(origin, direction, distance);
        while (board_contains(board, point) && board_at(board, point) == side) {
            ++count;
            distance += sign;
            point = point_at(origin, direction, distance);
        }
    }
    return count;
}

static GameResult line_result(const Board *board, Move move)
{
    Stone side = board_at(board, move);
    int d;
    if (side == STONE_EMPTY) return GAME_ONGOING;
    for (d = 0; d < 4; ++d) {
        int length = line_length(board, move, d);
        if ((side == STONE_BLACK && length == 5) || (side == STONE_WHITE && length >= 5))
            return side == STONE_BLACK ? GAME_BLACK_WIN : GAME_WHITE_WIN;
    }
    return GAME_ONGOING;
}

static int fours_in_direction(const Board *board, Move move, int direction)
{
    unsigned seen[5];
    int count = 0, start;
    for (start = -4; start <= 0; ++start) {
        int offset, stones = 0, empty = 0, i;
        unsigned mask = 0;
        for (offset = start; offset < start + 5; ++offset) {
            Move point = point_at(move, direction, offset);
            if (board_at(board, point) == STONE_BLACK) {
                ++stones;
                mask |= 1u << (unsigned)(offset + 4);
            } else if (empty_at(board, point)) ++empty;
        }
        if (stones != 4 || empty != 1) continue;
        /* The completing point must make exactly five in this direction.
         * Exact five wins even when another direction would be a foul. */
        if (board_at(board, point_at(move, direction, start - 1)) == STONE_BLACK ||
            board_at(board, point_at(move, direction, start + 5)) == STONE_BLACK) continue;
        for (i = 0; i < count && seen[i] != mask; ++i) {}
        if (i == count) seen[count++] = mask;
    }
    return count;
}

typedef struct { Move extension; unsigned mask; int direction; } Three;

static int possible_threes(const Board *board, Move move, Three *threes)
{
    int d, start, count = 0;
    for (d = 0; d < 4; ++d) {
        for (start = -3; start <= 0; ++start) {
            int offset, stones = 0, empty = 0;
            Three three = { { -1, -1 }, 0, d };
            /* An open four needs two empty ends, both able to make exact five.
             * A board edge is a blocked end, not an empty point. */
            if (!empty_at(board, point_at(move, d, start - 1)) ||
                !empty_at(board, point_at(move, d, start + 4)) ||
                board_at(board, point_at(move, d, start - 2)) == STONE_BLACK ||
                board_at(board, point_at(move, d, start + 5)) == STONE_BLACK) continue;
            for (offset = start; offset < start + 4; ++offset) {
                Move point = point_at(move, d, offset);
                if (board_at(board, point) == STONE_BLACK) {
                    ++stones;
                    three.mask |= 1u << (unsigned)(offset + 3);
                } else if (empty_at(board, point)) {
                    ++empty;
                    three.extension = point;
                }
            }
            if (stones == 3 && empty == 1) threes[count++] = three;
        }
    }
    return count;
}

static int same_three(Three a, Three b)
{
    return a.direction == b.direction && a.mask == b.mask;
}

static CourseFoul classify(Board *board, Move move)
{
    Three threes[16];
    int d, four_count = 0, count, i, j, possible = 0, real = 0;
    if (line_result(board, move) == GAME_BLACK_WIN) return COURSE_NO_FOUL;
    for (d = 0; d < 4; ++d)
        if (line_length(board, move, d) > 5) return COURSE_OVERLINE;
    for (d = 0; d < 4; ++d) {
        four_count += fours_in_direction(board, move, d);
        if (four_count >= 2) return COURSE_DOUBLE_FOUR;
    }
    count = possible_threes(board, move, threes);
    for (i = 0; i < count; ++i) {
        for (j = 0; j < i && !same_three(threes[i], threes[j]); ++j) {}
        possible += j == i;
    }
    if (possible < 2) return COURSE_NO_FOUL;
    for (i = 0; i < count; ++i) {
        CourseFoul foul;
        if (!threes[i].mask) continue;
        /* Recursive legality excludes fake threes whose only extension is a
         * double-three, double-four or overline. Each call adds one stone, so
         * recursion terminates without an arbitrary depth approximation. */
        board_place(board, threes[i].extension, STONE_BLACK);
        foul = classify(board, threes[i].extension);
        board_remove(board, threes[i].extension);
        if (foul != COURSE_NO_FOUL) continue;
        if (++real >= 2) return COURSE_DOUBLE_THREE;
        for (j = i + 1; j < count; ++j)
            if (same_three(threes[i], threes[j])) threes[j].mask = 0;
    }
    return COURSE_NO_FOUL;
}

CourseFoul course_foul_after_move(const Board *board, Move move)
{
    Board copy;
    if (!board || board_at(board, move) != STONE_BLACK) return COURSE_NO_FOUL;
    copy = *board;
    return classify(&copy, move);
}

static int playable(const Board *board, Move move, Stone side, const void *context)
{
    const CourseRuleConfig *config = (const CourseRuleConfig *)context;
    int center = board->size / 2;
    if (!empty_at(board, move) || stone_other(side) == STONE_EMPTY) return 0;
    if (config->center_first && board->move_count == 0 &&
        (side != STONE_BLACK || move.row != center || move.col != center)) return 0;
    if (board->move_count == 1 && side == STONE_WHITE) {
        if (config->white_opening == WHITE_OPEN_UPPER && move.row <= center) return 0;
        if (config->white_opening == WHITE_OPEN_LOWER && move.row >= center) return 0;
    }
    return 1;
}

static int legal(const Board *board, Move move, Stone side, const void *context)
{
    Board copy;
    if (!playable(board, move, side, context)) return 0;
    if (side == STONE_WHITE) return 1;
    copy = *board;
    board_place(&copy, move, side);
    return classify(&copy, move) == COURSE_NO_FOUL;
}

static int is_winning_move(const Board *board, Move move, Stone side, const void *context)
{
    int d;
    if (!playable(board, move, side, context)) return 0;
    for (d = 0; d < 4; ++d) {
        int count = 1, sign;
        for (sign = -1; sign <= 1; sign += 2) {
            int distance = sign;
            Move point = point_at(move, d, distance);
            while (board_contains(board, point) && board_at(board, point) == side) {
                ++count;
                distance += sign;
                point = point_at(move, d, distance);
            }
        }
        /* Exact five overrides every black foul. Nonwinning moves need no
         * recursive foul classification when the question is only "win?". */
        if (count == 5 || (side == STONE_WHITE && count > 5)) return 1;
    }
    return 0;
}

static int may_create_threat(const Board *board, Move move, Stone side, const void *context)
{
    int d, start;
    (void)context;
    if (!empty_at(board, move)) return 0;
    /* A new win must include the placed stone: somewhere in a length-five
     * window there are three old stones, this move, and a future completion.
     * False positives (including forbidden attacks) are checked normally. */
    for (d = 0; d < 4; ++d) for (start = -4; start <= 0; ++start) {
        int offset, stones = 1, empty = 0;
        for (offset = start; offset < start + 5; ++offset) {
            Move point;
            if (offset == 0) continue;
            point = point_at(move, d, offset);
            if (board_at(board, point) == side) ++stones;
            else if (empty_at(board, point)) ++empty;
        }
        if (stones != 4 || empty != 1) continue;
        if (side == STONE_BLACK &&
            (board_at(board, point_at(move, d, start - 1)) == STONE_BLACK ||
             board_at(board, point_at(move, d, start + 5)) == STONE_BLACK)) continue;
        return 1;
    }
    return 0;
}

static GameResult full_board_result(const void *context)
{
    return ((const CourseRuleConfig *)context)->plain_draw ? GAME_DRAW : GAME_WHITE_WIN;
}

static GameResult after_move(const Board *board, Move move, const void *context)
{
    GameResult result = line_result(board, move);
    if (result != GAME_ONGOING) return result;
    if (course_foul_after_move(board, move) != COURSE_NO_FOUL) return GAME_WHITE_WIN;
    return board_is_full(board) ? full_board_result(context) : GAME_ONGOING;
}

static GameResult position_result(const Board *board, const void *context)
{
    int row, col;
    /* A raw board has no last-move history. Only scan completed winning lines;
     * played fouls are adjudicated by Game using after_move. */
    for (row = 0; row < board->size; ++row)
        for (col = 0; col < board->size; ++col) {
            Move move = {row, col};
            GameResult result = line_result(board, move);
            if (result != GAME_ONGOING) return result;
        }
    return board_is_full(board) ? full_board_result(context) : GAME_ONGOING;
}

static GameResult no_moves_result(const Board *board, Stone side, const void *context)
{
    if (board_is_full(board)) return full_board_result(context);
    /* With empty points remaining, a black player forced into a foul loses. */
    return side == STONE_BLACK ? GAME_WHITE_WIN : GAME_BLACK_WIN;
}

RuleSet rules_course2025(const CourseRuleConfig *config)
{
    static const CourseRuleConfig defaults = {1, WHITE_OPEN_ANY, 0};
    /* Exact five has priority over every foul, so a nonoccupying opponent
     * placement cannot invalidate a winning point. General forbidden-move
     * legality is still nonlocal; RULES_LOCAL_LINES must remain unset. */
    RuleSet rules = {"course2025", legal, after_move, 0, RULES_STABLE_WIN_POINTS | RULES_LOCAL_WIN_POINTS,
                     playable, position_result, no_moves_result, is_winning_move, may_create_threat};
    rules.context = config ? config : &defaults;
    return rules;
}
