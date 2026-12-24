/* 对局状态机实现：维护轮次、落子记录、胜负锁定与任意步悔棋。 */
#include "gomoku/game.h"
#include <string.h>

/* 初始化对局，黑棋先手 */
int game_init(Game *game, int size, const RuleSet *rules)
{
    if (!game || !rules_valid(rules) || size < GOMOKU_MIN_SIZE || size > GOMOKU_MAX_SIZE)
        return 0;
    memset(game, 0, sizeof(*game));
    board_init(&game->board, size);
    game->rules = rules;
    game->to_move = STONE_BLACK;
    game->result = GAME_ONGOING;
    return 1;
}

/* 执行一手落子：通过 is_playable 校验后落盘、记入历史并更新终局状态 */
PlayStatus game_play(Game *game, Move move)
{
    if (game->result != GAME_ONGOING) return PLAY_GAME_OVER;
    if (!rules_is_playable(game->rules, &game->board, move, game->to_move)) return PLAY_ILLEGAL;
    board_place(&game->board, move, game->to_move);
    game->history[game->history_count++] = move;
    game->result = rules_after_move(game->rules, &game->board, move);
    game->to_move = stone_other(game->to_move);
    return PLAY_OK;
}

/* 撤销最近一手落子，恢复执棋方并将对局重新置为进行中 */
int game_undo(Game *game)
{
    Move move;
    if (!game || game->history_count == 0) return 0;
    move = game->history[--game->history_count];
    game->to_move = board_at(&game->board, move);
    board_remove(&game->board, move);
    game->result = GAME_ONGOING;
    return 1;
}
