#ifndef GOMOKU_ADAPTERS_H
#define GOMOKU_ADAPTERS_H

#include "gomoku/game.h"
#include "gomoku/ai.h"
#include <stdio.h>

/* 交互适配层仅负责输入输出与界面展示；对局状态由 Game 维护，决策由 AI 模块负责。 */

/* 通用调试终端（1-based 数字行列坐标，支持人机与自博弈） */
int terminal_run(Game *game, const SearchLimits *limits, Stone human_side,
                 FILE *input, FILE *output, FILE *diagnostics);
/* 课程标准终端（A1-O15 坐标、末手标记、计时、比分、悔棋及棋谱保存/加载/复盘）；
 * 调用前须在 limits 中注入单调时钟回调。 */
int course_terminal_run(Game *game, const SearchLimits *limits, Stone human_side,
                        int two_humans, FILE *input, FILE *output, FILE *diagnostics);
/* 面向自动对战与评测脚本的行文本协议适配器 */
int text_protocol_run(Game *game, const SearchLimits *limits,
                      FILE *input, FILE *output, FILE *diagnostics);
/* 固定局面测速模式：在三个预设 15x15 局面上搜索至 limits->max_depth 并输出节点数与耗时 */
int bench_run(const RuleSet *rules, const SearchLimits *limits, FILE *output);

#endif
