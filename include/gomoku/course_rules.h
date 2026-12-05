#ifndef GOMOKU_COURSE_RULES_H
#define GOMOKU_COURSE_RULES_H

#include "gomoku/rules.h"

/* Historical UCAS 2025 course semantics, not a claim of full RIF Renju.
 * Numeric rows increase from the bottom in the course terminal. */
typedef enum { WHITE_OPEN_ANY = 0, WHITE_OPEN_UPPER, WHITE_OPEN_LOWER } WhiteOpening;
/* plain_draw: 0 (default) scores a full board as a white win, as the 2026
 * match rules do; 1 keeps the historical draw. */
typedef struct { int center_first; WhiteOpening white_opening; int plain_draw; } CourseRuleConfig;
typedef enum { COURSE_NO_FOUL = 0, COURSE_OVERLINE, COURSE_DOUBLE_FOUR, COURSE_DOUBLE_THREE } CourseFoul;

/* Config must outlive rules/game/search. No mutable global rule state. */
RuleSet rules_course2025(const CourseRuleConfig *config);
/* Inspect a placed black stone; exact five takes precedence over every foul. */
CourseFoul course_foul_after_move(const Board *board, Move move);

#endif
