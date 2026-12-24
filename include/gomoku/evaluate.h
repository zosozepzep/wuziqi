#ifndef GOMOKU_EVALUATE_H
#define GOMOKU_EVALUATE_H

#include "gomoku/board.h"

/* 经典手工启发式棋型评分权重表 */
typedef struct {
    int open_four, closed_four;
    int open_three, closed_three;
    int open_two, closed_two;
    int broken_four, broken_three;
    int center;
} EvaluationWeights;

/* 返回默认的经典棋型权重配置 */
EvaluationWeights evaluation_default_weights(void);
/* 评估当前局面分值（从 side 视角）；仅作启发式估计，终局胜负由 RuleSet 裁定 */
int evaluate_position(const Board *board, Stone side, const EvaluationWeights *weights);
/* 基于连续棋子数计算空位的静态候选排序分 */
int evaluate_move_order(const Board *board, Move move, Stone side,
                        const EvaluationWeights *weights);
/* 基于经过落点的全部五格窗口统计棋型并计算排序分，可识别跳四与跳三 */
int evaluate_move_order_windows(const Board *board, Move move, Stone side,
                                const EvaluationWeights *weights);
/* 形状检测：落子后是否在某五格窗口内形成四枚同色子加一空位（不判定禁手合法性） */
int evaluate_creates_four(const Board *board, Move move, Stone side);
/* 形状检测：落子后是否在某方向形成可再补一子即成双五连点的活三（含跳活三） */
int evaluate_creates_open_three(const Board *board, Move move, Stone side);
/* 统计落子后各方向新形成的成五点总数（每方向最多计 2 个）；>=2 表示活四或双四形态 */
int evaluate_four_points(const Board *board, Move move, Stone side);
/* 计算棋盘单条完整直线的黑减白分值贡献 */
int evaluate_line(const Board *board, int direction, int index,
                  const EvaluationWeights *weights);
/* 计算某点到棋盘中心的位置加权分 */
int evaluate_center(const Board *board, Move move, const EvaluationWeights *weights);

#endif
