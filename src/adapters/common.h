#ifndef GOMOKU_ADAPTER_COMMON_H
#define GOMOKU_ADAPTER_COMMON_H

#include "gomoku/adapters.h"

#define COMMAND_CAPACITY 256
/* 1 = line, 0 = EOF, -1 = too long (remainder consumed). */
int read_command(FILE *input, char *buffer);
int split_command(char *buffer, char **tokens, int capacity);
int parse_integer(const char *text, int minimum, int maximum, int *value);
void print_board(const Board *board, FILE *output);
void print_search_stats(const SearchResult *result, FILE *output);
void print_stats_line(const SearchResult *result, FILE *output, const char *prefix);

#endif
