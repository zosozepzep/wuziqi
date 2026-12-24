#ifndef GOMOKU_RULES_H
#define GOMOKU_RULES_H

#include "gomoku/board.h"

/* 对局结果状态枚举 */
typedef enum {
    GAME_ONGOING = 0, GAME_DRAW, GAME_BLACK_WIN, GAME_WHITE_WIN
} GameResult;

/* 规则能力位：空位即可落子、无提子、胜负仅依赖落点所在四条直线且与历史无关 */
#define RULES_LOCAL_LINES 1u

/* 规则能力位：单步仅放一子且不提子；对手若不占据原有一步胜点，无法使其失效。
 * 允许连续冲四搜索据此推导强制防守，但不假设一般合法性判断可局部缓存。 */
#define RULES_STABLE_WIN_POINTS 2u

/* 规则能力位：仅“一步获胜”判断局部依赖于四条直线，一般禁手合法性仍需全局判断。 */
#define RULES_LOCAL_WIN_POINTS 4u

/* 抽象规则回调表。
 * 所有回调必须为确定性的只读函数，不得修改 board 或 context；
 * result_after_move 接收已落子后的棋盘；context 与 RuleSet 生命周期须覆盖整个对局。 */
typedef struct {
    const char *name;
    int (*is_legal)(const Board *board, Move move, Stone side, const void *context);
    GameResult (*result_after_move)(const Board *board, Move move, const void *context);
    const void *context;
    unsigned capabilities;
    /* 可选回调：判断输入着法是否允许落盘（允许黑方输入禁手以即时判负）；缺省则复用 is_legal */
    int (*is_playable)(const Board *board, Move move, Stone side, const void *context);
    /* 可选回调：检查无历史记录的导入棋盘是否已分胜负，避免将旧棋子误作末手重判禁手 */
    GameResult (*position_result)(const Board *board, const void *context);
    /* 可选回调：指定当前执棋方无合法着法时的对局结果（缺省判和棋） */
    GameResult (*no_moves_result)(const Board *board, Stone side, const void *context);
    /* 可选精确加速回调：等价于落子前判断是否合法且落子即胜，可跳过非胜点的复杂禁手计算 */
    int (*is_winning_move)(const Board *board, Move move, Stone side, const void *context);
    /* 可选必要条件过滤器：在无一步胜点时快速筛除不可能制造下一手胜点的着法，用于裁剪 VCF 候选 */
    int (*may_create_threat)(const Board *board, Move move, Stone side, const void *context);
} RuleSet;

/* 公共规则包装函数 */
int rules_valid(const RuleSet *rules);
int rules_is_legal(const RuleSet *rules, const Board *board, Move move, Stone side);
int rules_is_playable(const RuleSet *rules, const Board *board, Move move, Stone side);
GameResult rules_after_move(const RuleSet *rules, const Board *board, Move move);
/* 用于导入局面或搜索入口的静态终局检查；依赖历史的禁手结果由 Game 维护 */
GameResult rules_position_result(const RuleSet *rules, const Board *board);
GameResult rules_no_moves_result(const RuleSet *rules, const Board *board, Stone side);
Stone result_winner(GameResult result);
const char *result_name(GameResult result);

#endif
