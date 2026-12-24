#ifndef GOMOKU_GAME_H
#define GOMOKU_GAME_H

#include "gomoku/rules.h"

/* 完整对局上下文：整合棋盘、规则接口、轮次、结果与着法历史栈 */
typedef struct {
    Board board;
    const RuleSet *rules;
    Stone to_move;
    GameResult result;
    Move history[GOMOKU_MAX_CELLS];
    int history_count;
} Game;

/* 单步落子执行状态：成功、非法落点或对局已结束 */
typedef enum { PLAY_OK = 0, PLAY_ILLEGAL, PLAY_GAME_OVER } PlayStatus;

/* 初始化新对局，默认黑棋先行、对局处于进行中状态 */
int game_init(Game *game, int size, const RuleSet *rules);
/* 按当前规则执行一手落子，记录历史并更新胜负结果与轮次 */
PlayStatus game_play(Game *game, Move move);
/* 撤回最近一手落子，恢复对应执棋方并将对局重置为进行中 */
int game_undo(Game *game);

#endif
