#ifndef GOMOKU_LINE_RULES_H
#define GOMOKU_LINE_RULES_H

#include "gomoku/rules.h"

const RuleSet *rules_freestyle(void); /* Five or more, both sides unrestricted. */
const RuleSet *rules_exact_five(void); /* Exactly five; NOT Renju forbidden rules. */

#endif
