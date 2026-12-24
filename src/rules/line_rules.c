/* 无禁手（freestyle）与恰好五子（exact-five）基础连线规则实现。 */
#include "gomoku/line_rules.h"

/* exact=0 表示五子及以上获胜，exact=1 表示恰好五子获胜 */
typedef struct { int exact; } LineRuleConfig;

/* 任意空位均允许落子 */
static int legal(const Board *board, Move move, Stone side, const void *context)
{
    (void)context;
    return board_contains(board, move) && board_at(board, move) == STONE_EMPTY &&
           stone_other(side) != STONE_EMPTY;
}

/* 沿四个方向双向计数同色连子，判定胜负或满盘和棋 */
static GameResult after_move(const Board *board, Move move, const void *context)
{
    static const int directions[4][2] = {{0, 1}, {1, 0}, {1, 1}, {1, -1}};
    const LineRuleConfig *config = (const LineRuleConfig *)context;
    Stone side = board_at(board, move);
    int direction;
    if (side == STONE_EMPTY) return GAME_ONGOING;
    for (direction = 0; direction < 4; ++direction) {
        int count = 1, sign;
        for (sign = -1; sign <= 1; sign += 2) {
            Move next = {move.row + sign * directions[direction][0],
                         move.col + sign * directions[direction][1]};
            while (board_contains(board, next) && board_at(board, next) == side) {
                ++count;
                next.row += sign * directions[direction][0];
                next.col += sign * directions[direction][1];
            }
        }
        if ((config->exact && count == 5) || (!config->exact && count >= 5))
            return side == STONE_BLACK ? GAME_BLACK_WIN : GAME_WHITE_WIN;
    }
    return board_is_full(board) ? GAME_DRAW : GAME_ONGOING;
}

/* 返回无禁手规则静态单例 */
const RuleSet *rules_freestyle(void)
{
    static const LineRuleConfig config = {0};
    static const RuleSet rules = {"freestyle", legal, after_move, &config, RULES_LOCAL_LINES, 0, 0, 0, 0, 0};
    return &rules;
}

/* 返回恰好五子规则静态单例 */
const RuleSet *rules_exact_five(void)
{
    static const LineRuleConfig config = {1};
    static const RuleSet rules = {"exact-five", legal, after_move, &config, RULES_LOCAL_LINES, 0, 0, 0, 0, 0};
    return &rules;
}
