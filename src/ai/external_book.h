#ifndef GOMOKU_EXTERNAL_BOOK_H
#define GOMOKU_EXTERNAL_BOOK_H

#include "gomoku/board.h"
#include "gomoku/rules.h"
#include <stdint.h>

/* Load an external sorted binary D4-symmetric opening book (.gbook, magic "GBK1").
 * Returns 1 on success, 0 on failure (leaving any previous book cleared). */
int external_book_load(const char *path);

/* Number of entries currently loaded in the external opening book (0 if none). */
int external_book_size(void);

/* Maximum board->move_count supported by the loaded external book (0 if none). */
int external_book_max_ply(void);

/* Lookup a canonical D4-symmetric Renju opening move (course2025, 15x15).
 * Returns 1 and writes *out_move when matched and legal; 0 otherwise. */
int external_book_lookup(const Board *board, Stone side, const RuleSet *rules, Move *out_move);

#endif
