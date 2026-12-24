/* 交互适配层内部共享工具接口：命令读取、分词、整数解析与棋盘/统计打印。 */
#ifndef GOMOKU_ADAPTER_COMMON_H
#define GOMOKU_ADAPTER_COMMON_H

#include "gomoku/adapters.h"

/* 单行命令输入缓冲区最大容量 */
#define COMMAND_CAPACITY 256
/* 读取一行输入：返回 1 表示成功，0 表示 EOF，-1 表示单行超长（剩余字符已丢弃） */
int read_command(FILE *input, char *buffer);
/* 按空白字符切分命令为若干词元，超出 capacity 时返回 capacity + 1 */
int split_command(char *buffer, char **tokens, int capacity);
/* 解析处于 [minimum, maximum] 闭区间内的十进制整数 */
int parse_integer(const char *text, int minimum, int maximum, int *value);
/* 以 1-based 数字行列坐标格式打印棋盘（供通用终端使用） */
void print_board(const Board *board, FILE *output);
/* 按默认前缀 "search" 输出单步搜索诊断统计行 */
void print_search_stats(const SearchResult *result, FILE *output);
/* 按指定前缀输出单步搜索的深度、节点数、耗时、置换表与算杀统计 */
void print_stats_line(const SearchResult *result, FILE *output, const char *prefix);

#endif
