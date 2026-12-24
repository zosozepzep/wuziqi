#ifndef GOMOKU_LINE_RULES_H
#define GOMOKU_LINE_RULES_H

#include "gomoku/rules.h"

/* 返回无禁手规则（黑白双方五子或长连均获胜） */
const RuleSet *rules_freestyle(void);
/* 返回恰好五子规则（黑白均无禁手，仅恰好连续五子获胜，不含连珠禁手） */
const RuleSet *rules_exact_five(void);

#endif
