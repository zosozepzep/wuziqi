#include "gomoku/evaluate.h"
#include <stdlib.h>

static const int directions[4][2] = {{0, 1}, {1, 0}, {1, 1}, {1, -1}};

EvaluationWeights evaluation_default_weights(void)
{
    EvaluationWeights weights = {50000, 8000, 2000, 250, 100, 15, 7000, 700, 2};
    return weights;
}

static int run_score(int length, int open, const EvaluationWeights *weights)
{
    if (open == 0) return 0;
    if (length == 4) return open == 2 ? weights->open_four : weights->closed_four;
    if (length == 3) return open == 2 ? weights->open_three : weights->closed_three;
    if (length == 2) return open == 2 ? weights->open_two : weights->closed_two;
    return 0; /* Five/overline is handled by rules, not heuristic scoring. */
}

static int score_line(const Stone *line, int length, Stone side,
                      const EvaluationWeights *weights)
{
    int i = 0, score = 0;
    while (i < length) {
        int start, open;
        if (line[i] != side) { ++i; continue; }
        start = i;
        while (i < length && line[i] == side) ++i;
        open = (start > 0 && line[start - 1] == STONE_EMPTY) +
               (i < length && line[i] == STONE_EMPTY);
        score += run_score(i - start, open, weights);
    }
    /* Internal gaps: XX.XX / X.XXX, and open X.XX / XX.X. */
    for (i = 0; i + 4 < length; ++i) {
        int j, stones = 0, empty = 0;
        if (line[i] != side || line[i + 4] != side) continue;
        for (j = 0; j < 5; ++j) {
            stones += line[i + j] == side;
            empty += line[i + j] == STONE_EMPTY;
        }
        if (stones == 4 && empty == 1) score += weights->broken_four;
    }
    for (i = 1; i + 4 < length; ++i) {
        int j, stones = 0;
        if (line[i - 1] != STONE_EMPTY || line[i + 4] != STONE_EMPTY ||
            line[i] != side || line[i + 3] != side) continue;
        for (j = 0; j < 4; ++j) stones += line[i + j] == side;
        if (stones == 3 && (line[i + 1] == STONE_EMPTY || line[i + 2] == STONE_EMPTY))
            score += weights->broken_three;
    }
    return score;
}

int evaluate_line(const Board *board, int direction, int index,
                  const EvaluationWeights *weights)
{
    Stone line[GOMOKU_MAX_SIZE];
    int length = 0, row;
    for (row = 0; row < board->size; ++row) {
        int r = row, col;
        if (direction == 0) { r = index; col = row; }
        else if (direction == 1) col = index;
        else if (direction == 2) col = row - index + board->size - 1;
        else col = index - row;
        if (r >= 0 && r < board->size && col >= 0 && col < board->size)
            line[length++] = board->cells[r][col];
    }
    if (length < 5) return 0;
    return score_line(line, length, STONE_BLACK, weights) -
           score_line(line, length, STONE_WHITE, weights);
}

int evaluate_center(const Board *board, Move move, const EvaluationWeights *weights)
{
    return (2 * (board->size - 1) - abs(2 * move.row - board->size + 1) -
            abs(2 * move.col - board->size + 1)) * weights->center;
}

int evaluate_position(const Board *board, Stone side, const EvaluationWeights *weights)
{
    int row, col, direction, score = 0;
    Stone other = stone_other(side);
    for (direction = 0; direction < 4; ++direction) {
        int dr = directions[direction][0], dc = directions[direction][1];
        for (row = 0; row < board->size; ++row) {
            for (col = 0; col < board->size; ++col) {
                Move previous = {row - dr, col - dc};
                Move point = {row, col};
                Stone line[GOMOKU_MAX_SIZE];
                int length = 0;
                if (board_contains(board, previous)) continue;
                while (board_contains(board, point)) {
                    line[length++] = board_at(board, point);
                    point.row += dr;
                    point.col += dc;
                }
                if (length < 5) continue;
                score += score_line(line, length, side, weights);
                score -= score_line(line, length, other, weights);
            }
        }
    }
    for (row = 0; row < board->size; ++row) {
        for (col = 0; col < board->size; ++col) {
            int centrality = 2 * (board->size - 1) - abs(2 * row - board->size + 1) -
                             abs(2 * col - board->size + 1);
            if (board->cells[row][col] == side) score += centrality * weights->center;
            else if (board->cells[row][col] == other) score -= centrality * weights->center;
        }
    }
    /* Leave a wide gap between heuristics and proven tactical results. */
    if (score > 1000000) return 1000000;
    if (score < -1000000) return -1000000;
    return score;
}

static int local_potential(const Board *board, Move move, Stone side,
                           const EvaluationWeights *weights)
{
    int direction, score = 0;
    for (direction = 0; direction < 4; ++direction) {
        int count = 1, open = 0, sign;
        for (sign = -1; sign <= 1; sign += 2) {
            Move point = {move.row + sign * directions[direction][0],
                          move.col + sign * directions[direction][1]};
            while (board_contains(board, point) && board_at(board, point) == side) {
                ++count;
                point.row += sign * directions[direction][0];
                point.col += sign * directions[direction][1];
            }
            open += board_contains(board, point) && board_at(board, point) == STONE_EMPTY;
        }
        score += count >= 5 ? 100000 : run_score(count, open, weights);
    }
    return score;
}

int evaluate_move_order(const Board *board, Move move, Stone side,
                        const EvaluationWeights *weights)
{
    int center = 2 * (board->size - 1) - abs(2 * move.row - board->size + 1) -
                 abs(2 * move.col - board->size + 1);
    return local_potential(board, move, side, weights) +
           local_potential(board, move, stone_other(side), weights) + center * weights->center;
}

#define LINE_OUTSIDE 3

/* Nine points centred on the move along one direction; index 4 is the move. */
static void read_span(const Board *board, Move move, int direction, unsigned char *cells)
{
    int size = board->size;
    int dr = directions[direction][0], dc = directions[direction][1];
    int r = move.row - 4 * dr, c = move.col - 4 * dc;
    int i;
    for (i = 0; i < 9; ++i, r += dr, c += dc) {
        if (r >= 0 && r < size && c >= 0 && c < size)
            cells[i] = (unsigned char)board->cells[r][c];
        else
            cells[i] = LINE_OUTSIDE;
    }
}

static int read_span_count(const Board *board, Move move, int direction, Stone side, unsigned char *cells)
{
    int size = board->size;
    int dr = directions[direction][0], dc = directions[direction][1];
    int r = move.row - 4 * dr, c = move.col - 4 * dc;
    int i, count = 0;
    for (i = 0; i < 9; ++i, r += dr, c += dc) {
        if (r >= 0 && r < size && c >= 0 && c < size) {
            unsigned char v = (unsigned char)board->cells[r][c];
            cells[i] = v;
            if (i != 4 && v == (unsigned char)side) ++count;
        } else {
            cells[i] = LINE_OUTSIDE;
        }
    }
    return count;
}

typedef struct { int five, four_points, threes, twos; } SpanShape;

static SpanShape span_shape(const unsigned char *cells, Stone side)
{
    SpanShape shape = {0, 0, 0, 0};
    int start, first_completion = -1;
    for (start = 0; start <= 4; ++start) {
        int i, stones = 1, empty = -1, usable = 1;
        for (i = start; i < start + 5 && usable; ++i) {
            if (i == 4) continue;
            if (cells[i] == side) ++stones;
            else if (cells[i] == STONE_EMPTY) empty = i;
            else usable = 0;
        }
        if (!usable) continue;
        if (stones == 5) shape.five = 1;
        else if (stones == 4) {
            if (first_completion < 0) { first_completion = empty; shape.four_points = 1; }
            else if (empty != first_completion) shape.four_points = 2;
        } else if (stones == 3) ++shape.threes;
        else if (stones == 2) ++shape.twos;
    }
    return shape;
}

static int span_score(const SpanShape *shape, const EvaluationWeights *weights)
{
    if (shape->five) return 100000;
    if (shape->four_points) return shape->four_points > 1 ? weights->open_four : weights->closed_four;
    if (shape->threes) return shape->threes > 1 ? weights->open_three : weights->closed_three;
    if (shape->twos) return shape->twos > 1 ? weights->open_two : weights->closed_two;
    return 0;
}

int evaluate_move_order_windows(const Board *board, Move move, Stone side,
                                const EvaluationWeights *weights)
{
    int direction, score = evaluate_center(board, move, weights);
    Stone other = stone_other(side);
    for (direction = 0; direction < 4; ++direction) {
        unsigned char cells[9];
        SpanShape own, enemy;
        read_span(board, move, direction, cells);
        own = span_shape(cells, side);
        enemy = span_shape(cells, other);
        score += span_score(&own, weights) + span_score(&enemy, weights);
    }
    return score;
}

/* Number of distinct empty cells of a nine-cell line that complete a five of side. */
static int completion_points(const unsigned char *cells, Stone side)
{
    unsigned char completes[9] = {0};
    int start, i, count = 0;
    for (start = 0; start <= 4; ++start) {
        int stones = 0, empty = -1;
        for (i = start; i < start + 5; ++i) {
            if (cells[i] == side) ++stones;
            else if (cells[i] == STONE_EMPTY) empty = i;
            else { stones = -9; }
        }
        if (stones == 4 && empty >= 0) completes[empty] = 1;
    }
    for (i = 0; i < 9; ++i) count += completes[i];
    return count;
}

int evaluate_creates_open_three(const Board *board, Move move, Stone side)
{
    int direction, i;
    if (!board_contains(board, move) || board_at(board, move) != STONE_EMPTY) return 0;
    for (direction = 0; direction < 4; ++direction) {
        unsigned char cells[9];
        read_span(board, move, direction, cells);
        cells[4] = (unsigned char)side;
        for (i = 0; i < 9; ++i) {
            int open;
            if (cells[i] != STONE_EMPTY) continue;
            cells[i] = (unsigned char)side;
            open = completion_points(cells, side) >= 2;
            cells[i] = STONE_EMPTY;
            if (open) return 1;
        }
    }
    return 0;
}

int evaluate_four_points(const Board *board, Move move, Stone side)
{
    int direction, total = 0;
    if (!board_contains(board, move) || board->cells[move.row][move.col] != STONE_EMPTY) return 0;
    for (direction = 0; direction < 4; ++direction) {
        unsigned char cells[9];
        if (read_span_count(board, move, direction, side, cells) < 3) continue;
        total += span_shape(cells, side).four_points;
    }
    return total;
}

int evaluate_creates_four(const Board *board, Move move, Stone side)
{
    int direction;
    if (!board_contains(board, move) || board->cells[move.row][move.col] != STONE_EMPTY) return 0;
    for (direction = 0; direction < 4; ++direction) {
        unsigned char cells[9];
        if (read_span_count(board, move, direction, side, cells) < 3) continue;
        if (span_shape(cells, side).four_points) return 1;
    }
    return 0;
}
