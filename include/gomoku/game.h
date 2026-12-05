#ifndef GOMOKU_GAME_H
#define GOMOKU_GAME_H

#include "gomoku/rules.h"

typedef struct {
    Board board;
    const RuleSet *rules;
    Stone to_move;
    GameResult result;
    Move history[GOMOKU_MAX_CELLS];
    int history_count;
} Game;

typedef enum { PLAY_OK = 0, PLAY_ILLEGAL, PLAY_GAME_OVER } PlayStatus;

int game_init(Game *game, int size, const RuleSet *rules);
PlayStatus game_play(Game *game, Move move);
int game_undo(Game *game);

#endif
