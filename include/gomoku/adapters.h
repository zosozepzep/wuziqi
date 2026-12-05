#ifndef GOMOKU_ADAPTERS_H
#define GOMOKU_ADAPTERS_H

#include "gomoku/game.h"
#include "gomoku/ai.h"
#include <stdio.h>

/* Adapters own I/O only. Game owns turns/rules, and AI owns move selection. */
int terminal_run(Game *game, const SearchLimits *limits, Stone human_side,
                 FILE *input, FILE *output, FILE *diagnostics);
/* Historical course display/input. limits must provide a monotonic clock. */
int course_terminal_run(Game *game, const SearchLimits *limits, Stone human_side,
                        int two_humans, FILE *input, FILE *output, FILE *diagnostics);
int text_protocol_run(Game *game, const SearchLimits *limits,
                      FILE *input, FILE *output, FILE *diagnostics);
/* Search three built-in 15x15 positions to limits->max_depth and print node
 * counts and timing. limits must provide a clock; budgets should be off. */
int bench_run(const RuleSet *rules, const SearchLimits *limits, FILE *output);

#endif
