#ifndef GOMOKU_RENJU_RULES_H
#define GOMOKU_RENJU_RULES_H

#include "gomoku/rules.h"

/* 标准连珠禁手规则定义。
 * 终端中数字行号自下而上递增，白方首手区域选项据此约定上下半盘。 */
typedef enum { WHITE_OPEN_ANY = 0, WHITE_OPEN_UPPER, WHITE_OPEN_LOWER } WhiteOpening;

/* 连珠规则配置项：
 * center_first：1 表示黑棋首手必须落于天元；
 * white_opening：限制白棋首手落点区域；
 * plain_draw：0（默认）按竞赛规则满盘计白方胜，1 则计和棋。 */
typedef struct { int center_first; WhiteOpening white_opening; int plain_draw; } RenjuRuleConfig;

/* 黑棋禁手分类枚举：无禁手、长连、双四、双活三 */
typedef enum { RENJU_NO_FOUL = 0, RENJU_OVERLINE, RENJU_DOUBLE_FOUR, RENJU_DOUBLE_THREE } RenjuFoul;

/* 根据配置构造连珠规则对象；config 生命周期须覆盖整个对局与搜索过程 */
RuleSet rules_renju(const RenjuRuleConfig *config);
/* 检查已落盘黑棋是否构成禁手；恰好五子相连优先于所有禁手 */
RenjuFoul renju_foul_after_move(const Board *board, Move move);

#endif
