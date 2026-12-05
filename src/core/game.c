#include "gomoku/game.h"
#include <string.h>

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
