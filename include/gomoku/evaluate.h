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
/* Black-minus-white contribution of one complete board line. */
int evaluate_line(const Board *board, int direction, int index,
                  const EvaluationWeights *weights);
int evaluate_center(const Board *board, Move move, const EvaluationWeights *weights);

#endif
