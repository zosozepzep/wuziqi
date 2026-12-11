#include "gomoku/course_rules.h"

/* Definitions: reference/Homework_final.pdf pp. 6-8 and
 * forbiddenMoveRules.pdf pp. 9, 11-14 (see docs/COURSE_REFERENCE.md).
 * Enumerate stone sets instead of counting directions: two fours can share
 * a direction, and the two winning ends of one open four count only once. */
static const int directions[4][2] = {{0, 1}, {1, 0}, {1, 1}, {1, -1}};

#define COURSE_OUT 3

static int line_length(const Board *board, Move origin, int direction)
{
    int size = board->size;
    int dr = directions[direction][0], dc = directions[direction][1];
    Stone side = board->cells[origin.row][origin.col];
    int count = 1, r, c;
    for (r = origin.row - dr, c = origin.col - dc;
         r >= 0 && r < size && c >= 0 && c < size && board->cells[r][c] == side;
         r -= dr, c -= dc) ++count;
    for (r = origin.row + dr, c = origin.col + dc;
         r >= 0 && r < size && c >= 0 && c < size && board->cells[r][c] == side;
         r += dr, c += dc) ++count;
    return count;
}

static GameResult line_result(const Board *board, Move move)
{
    Stone side = board->cells[move.row][move.col];
    int d;
    if (side == STONE_EMPTY) return GAME_ONGOING;
    for (d = 0; d < 4; ++d) {
        int length = line_length(board, move, d);
        if ((side == STONE_BLACK && length == 5) || (side == STONE_WHITE && length >= 5))
            return side == STONE_BLACK ? GAME_BLACK_WIN : GAME_WHITE_WIN;
    }
    return GAME_ONGOING;
}

typedef struct { Move extension; unsigned mask; int direction; } Three;

static int same_three(Three a, Three b)
{
    return a.direction == b.direction && a.mask == b.mask;
}

/* Extract 11 cells centred on move (index 5 = STONE_BLACK) along direction d.
 * Returns the count of existing black stones in offsets [-4, +4] excluding centre. */
static int read_black_line11(const Board *board, Move move, int d, unsigned char line[11])
{
    int size = board->size;
    int dr = directions[d][0], dc = directions[d][1];
    int r = move.row - 5 * dr, c = move.col - 5 * dc;
    int i, near_black = 0;
    for (i = 0; i < 11; ++i, r += dr, c += dc) {
        if (i == 5) {
            line[5] = STONE_BLACK;
        } else if (r >= 0 && r < size && c >= 0 && c < size) {
            unsigned char cell = (unsigned char)board->cells[r][c];
            line[i] = cell;
            if (cell == STONE_BLACK && i >= 1 && i <= 9) ++near_black;
        } else {
            line[i] = COURSE_OUT;
        }
    }
    return near_black;
}

static int run_length_line11(const unsigned char line[11])
{
    int count = 1, i;
    for (i = 4; i >= 0 && line[i] == STONE_BLACK; --i) ++count;
    for (i = 6; i < 11 && line[i] == STONE_BLACK; ++i) ++count;
    return count;
}

static int fours_in_line11(const unsigned char line[11])
{
    unsigned seen[5];
    int count = 0, start;
    for (start = 1; start <= 5; ++start) {
        int offset, stones = 0, empty = 0, i;
        unsigned mask = 0;
        for (offset = start; offset < start + 5; ++offset) {
            unsigned char cell = line[offset];
            if (cell == STONE_BLACK) {
                ++stones;
                mask |= 1u << (unsigned)(offset - 1);
            } else if (cell == STONE_EMPTY) {
                ++empty;
            }
        }
        if (stones != 4 || empty != 1) continue;
        if (line[start - 1] == STONE_BLACK || line[start + 5] == STONE_BLACK) continue;
        for (i = 0; i < count && seen[i] != mask; ++i) {}
        if (i == count) seen[count++] = mask;
    }
    return count;
}

static int possible_threes_in_line11(const unsigned char line[11], Move move, int d, Three *threes, int count)
{
    int start;
    int dr = directions[d][0], dc = directions[d][1];
    for (start = 2; start <= 5; ++start) {
        int offset, stones = 0, empty = 0;
        Three three = { { -1, -1 }, 0, d };
        if (line[start - 1] != STONE_EMPTY || line[start + 4] != STONE_EMPTY ||
            line[start - 2] == STONE_BLACK || line[start + 5] == STONE_BLACK) continue;
        for (offset = start; offset < start + 4; ++offset) {
            unsigned char cell = line[offset];
            if (cell == STONE_BLACK) {
                ++stones;
                three.mask |= 1u << (unsigned)(offset - 2);
            } else if (cell == STONE_EMPTY) {
                ++empty;
                three.extension.row = move.row + (offset - 5) * dr;
                three.extension.col = move.col + (offset - 5) * dc;
            }
        }
        if (stones == 3 && empty == 1) threes[count++] = three;
    }
    return count;
}

static CourseFoul classify_readonly(const Board *board, Move move, int placed);

static CourseFoul classify_mutable(Board *board, Move move)
{
    unsigned char lines[4][11];
    int near_b[4], run[4];
    int d, active_dirs = 0, max_b = 0, four_count = 0, count = 0, i, j, possible = 0, real = 0;
    Three threes[16];

    for (d = 0; d < 4; ++d) {
        near_b[d] = read_black_line11(board, move, d, lines[d]);
        run[d] = run_length_line11(lines[d]);
        if (run[d] == 5) return COURSE_NO_FOUL;
        if (near_b[d] >= 2) {
            ++active_dirs;
            if (near_b[d] > max_b) max_b = near_b[d];
        }
    }
    for (d = 0; d < 4; ++d)
        if (run[d] > 5) return COURSE_OVERLINE;
    /* Without at least two directions having >=2 black stones, or one direction
     * having >=3 black stones, neither double-four nor double-three is possible. */
    if (!active_dirs || (active_dirs == 1 && max_b < 3)) return COURSE_NO_FOUL;
    for (d = 0; d < 4; ++d) {
        if (near_b[d] < 3) continue;
        four_count += fours_in_line11(lines[d]);
        if (four_count >= 2) return COURSE_DOUBLE_FOUR;
    }
    for (d = 0; d < 4; ++d) {
        if (near_b[d] < 2) continue;
        count = possible_threes_in_line11(lines[d], move, d, threes, count);
    }
    for (i = 0; i < count; ++i) {
        for (j = 0; j < i && !same_three(threes[i], threes[j]); ++j) {}
        possible += j == i;
    }
    if (possible < 2) return COURSE_NO_FOUL;
    for (i = 0; i < count; ++i) {
        CourseFoul foul;
        if (!threes[i].mask) continue;
        board->cells[threes[i].extension.row][threes[i].extension.col] = STONE_BLACK;
        ++board->move_count;
        foul = classify_mutable(board, threes[i].extension);
        board->cells[threes[i].extension.row][threes[i].extension.col] = STONE_EMPTY;
        --board->move_count;
        if (foul != COURSE_NO_FOUL) continue;
        if (++real >= 2) return COURSE_DOUBLE_THREE;
        for (j = i + 1; j < count; ++j)
            if (same_three(threes[i], threes[j])) threes[j].mask = 0;
    }
    return COURSE_NO_FOUL;
}

static CourseFoul classify_readonly(const Board *board, Move move, int placed)
{
    unsigned char lines[4][11];
    int near_b[4], run[4];
    int d, active_dirs = 0, max_b = 0, four_count = 0, count = 0, i, j, possible = 0, real = 0;
    Three threes[16];
    Board copy;

    for (d = 0; d < 4; ++d) {
        near_b[d] = read_black_line11(board, move, d, lines[d]);
        run[d] = run_length_line11(lines[d]);
        if (run[d] == 5) return COURSE_NO_FOUL;
        if (near_b[d] >= 2) {
            ++active_dirs;
            if (near_b[d] > max_b) max_b = near_b[d];
        }
    }
    for (d = 0; d < 4; ++d)
        if (run[d] > 5) return COURSE_OVERLINE;
    if (!active_dirs || (active_dirs == 1 && max_b < 3)) return COURSE_NO_FOUL;
    for (d = 0; d < 4; ++d) {
        if (near_b[d] < 3) continue;
        four_count += fours_in_line11(lines[d]);
        if (four_count >= 2) return COURSE_DOUBLE_FOUR;
    }
    for (d = 0; d < 4; ++d) {
        if (near_b[d] < 2) continue;
        count = possible_threes_in_line11(lines[d], move, d, threes, count);
    }
    for (i = 0; i < count; ++i) {
        for (j = 0; j < i && !same_three(threes[i], threes[j]); ++j) {}
        possible += j == i;
    }
    if (possible < 2) return COURSE_NO_FOUL;
    /* Only copy the board when recursive fake-three verification is actually needed. */
    copy = *board;
    if (!placed) {
        copy.cells[move.row][move.col] = STONE_BLACK;
        ++copy.move_count;
    }
    for (i = 0; i < count; ++i) {
        CourseFoul foul;
        if (!threes[i].mask) continue;
        copy.cells[threes[i].extension.row][threes[i].extension.col] = STONE_BLACK;
        ++copy.move_count;
        foul = classify_mutable(&copy, threes[i].extension);
        copy.cells[threes[i].extension.row][threes[i].extension.col] = STONE_EMPTY;
        --copy.move_count;
        if (foul != COURSE_NO_FOUL) continue;
        if (++real >= 2) return COURSE_DOUBLE_THREE;
        for (j = i + 1; j < count; ++j)
            if (same_three(threes[i], threes[j])) threes[j].mask = 0;
    }
    return COURSE_NO_FOUL;
}

CourseFoul course_foul_after_move(const Board *board, Move move)
{
    if (!board || board_at(board, move) != STONE_BLACK) return COURSE_NO_FOUL;
    return classify_readonly(board, move, 1);
}

static int playable(const Board *board, Move move, Stone side, const void *context)
{
    const CourseRuleConfig *config = (const CourseRuleConfig *)context;
    int center = board->size / 2;
    if (move.row < 0 || move.col < 0 || move.row >= board->size || move.col >= board->size ||
        board->cells[move.row][move.col] != STONE_EMPTY || stone_other(side) == STONE_EMPTY) return 0;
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
    if (!playable(board, move, side, context)) return 0;
    if (side == STONE_WHITE) return 1;
    return classify_readonly(board, move, 0) == COURSE_NO_FOUL;
}

static int is_winning_move(const Board *board, Move move, Stone side, const void *context)
{
    int d, size = board->size;
    if (!playable(board, move, side, context)) return 0;
    for (d = 0; d < 4; ++d) {
        int dr = directions[d][0], dc = directions[d][1];
        int count = 1, r, c;
        for (r = move.row - dr, c = move.col - dc;
             r >= 0 && r < size && c >= 0 && c < size && board->cells[r][c] == side;
             r -= dr, c -= dc) ++count;
        for (r = move.row + dr, c = move.col + dc;
             r >= 0 && r < size && c >= 0 && c < size && board->cells[r][c] == side;
             r += dr, c += dc) ++count;
        /* Exact five overrides every black foul. Nonwinning moves need no
         * recursive foul classification when the question is only "win?". */
        if (count == 5 || (side == STONE_WHITE && count > 5)) return 1;
    }
    return 0;
}

static int may_create_threat(const Board *board, Move move, Stone side, const void *context)
{
    int d, size = board->size;
    (void)context;
    if (move.row < 0 || move.col < 0 || move.row >= size || move.col >= size ||
        board->cells[move.row][move.col] != STONE_EMPTY) return 0;
    /* A new win must include the placed stone: somewhere in a length-five
     * window there are three old stones, this move, and a future completion.
     * False positives (including forbidden attacks) are checked normally. */
    for (d = 0; d < 4; ++d) {
        int dr = directions[d][0], dc = directions[d][1];
        unsigned char line[11];
        int i, start, near_side = 0;
        int r = move.row - 5 * dr, c = move.col - 5 * dc;
        for (i = 0; i < 11; ++i, r += dr, c += dc) {
            if (i == 5) {
                line[5] = (unsigned char)side;
            } else if (r >= 0 && r < size && c >= 0 && c < size) {
                unsigned char cell = (unsigned char)board->cells[r][c];
                line[i] = cell;
                if (cell == (unsigned char)side && i >= 1 && i <= 9) ++near_side;
            } else {
                line[i] = COURSE_OUT;
            }
        }
        if (near_side < 3) continue;
        for (start = 1; start <= 5; ++start) {
            int offset, stones = 0, empty = 0;
            for (offset = start; offset < start + 5; ++offset) {
                if (line[offset] == (unsigned char)side) ++stones;
                else if (line[offset] == STONE_EMPTY) ++empty;
            }
            if (stones != 4 || empty != 1) continue;
            if (side == STONE_BLACK && (line[start - 1] == STONE_BLACK || line[start + 5] == STONE_BLACK)) continue;
            return 1;
        }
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
