#ifndef GOMOKU_EVALUATE_H
#define GOMOKU_EVALUATE_H

#include "gomoku/board.h"

typedef struct {
    int open_four, closed_four;
    int open_three, closed_three;
    int open_two, closed_two;
    int broken_four, broken_three;
    int center;
} EvaluationWeights;

EvaluationWeights evaluation_default_weights(void);
/* A heuristic only; all terminal results are determined by RuleSet. */
int evaluate_position(const Board *board, Stone side, const EvaluationWeights *weights);
int evaluate_move_order(const Board *board, Move move, Stone side,
                        const EvaluationWeights *weights);
/* Same role as evaluate_move_order, but shapes are counted over every
 * five-point window through the move, so broken fours/threes are seen. */
int evaluate_move_order_windows(const Board *board, Move move, Stone side,
                                const EvaluationWeights *weights);
/* Would placing side on the empty point leave a five-point window through it
 * holding four of side's stones and one empty point (no opposing stone)?
 * A shape test only: legality and overlines are the caller's concern. */
int evaluate_creates_four(const Board *board, Move move, Stone side);
/* Would placing side on the empty point leave, in some direction, a shape
 * that one more stone of side turns into two different five-completing
 * points (an open three, including the split form)? A shape test only. */
int evaluate_creates_open_three(const Board *board, Move move, Stone side);
/* Number of five-completing points the stone would create, counted per
 * direction (at most two each). Two or more means an open four or a double
 * four by shape; legality is the caller's concern. */
int evaluate_four_points(const Board *board, Move move, Stone side);
/* Black-minus-white contribution of one complete board line. */
int evaluate_line(const Board *board, int direction, int index,
                  const EvaluationWeights *weights);
int evaluate_center(const Board *board, Move move, const EvaluationWeights *weights);

#endif
