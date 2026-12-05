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
