/* 外挂二进制 D4 对称开局库（GBK1 格式）加载与查询接口。 */
#ifndef GOMOKU_EXTERNAL_BOOK_H
#define GOMOKU_EXTERNAL_BOOK_H

#include "gomoku/board.h"
#include "gomoku/rules.h"
#include <stdint.h>

/* 加载外部有序二进制开局库（.gbook，文件头 "GBK1"）；成功返回 1，失败返回 0 并清空旧库 */
int external_book_load(const char *path);

/* 返回当前已加载开局库的局面条目数，未加载时返回 0 */
int external_book_size(void);

/* 返回当前开局库支持的最大手数，未加载时返回 0 */
int external_book_max_ply(void);

/* 按 D4 八对称归约查询 15x15 renju 开局推荐着法；命中且经规则合法性校验返回 1 */
int external_book_lookup(const Board *board, Stone side, const RuleSet *rules, Move *out_move);

#endif
