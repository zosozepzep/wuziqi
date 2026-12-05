#ifndef GOMOKU_RULES_H
#define GOMOKU_RULES_H

#include "gomoku/board.h"

typedef enum {
    GAME_ONGOING = 0, GAME_DRAW, GAME_BLACK_WIN, GAME_WHITE_WIN
} GameResult;

/* Opt-in contract: empty-point legality; a win depends only on the four lines
 * through the move; placement only, no captures or history-dependent rules. */
#define RULES_LOCAL_LINES 1u

/* Placement-only, one point per move: an opponent move cannot invalidate an
 * existing immediate winning point except by occupying it. Winning-move
 * legality must also remain stable. This enables forced-defense VCF without
 * promising that general legality/threat computation can be cached locally. */
#define RULES_STABLE_WIN_POINTS 2u

/* Only the immediate-winning-move predicate is local to the four lines.
 * This does NOT make general legality (e.g. recursive fake threes) local. */
#define RULES_LOCAL_WIN_POINTS 4u

/* Callbacks must be deterministic and must not mutate the board/context.
 * result_after_move receives a board with the move already applied.
 * Context and RuleSet must outlive the game/search. */
typedef struct {
    const char *name;
    int (*is_legal)(const Board *board, Move move, Stone side, const void *context);
    GameResult (*result_after_move)(const Board *board, Move move, const void *context);
    const void *context;
    unsigned capabilities;
    /* Optional: accept an input move which may lose by foul. AI uses is_legal.
     * If absent, input moves use is_legal as before. */
    int (*is_playable)(const Board *board, Move move, Stone side, const void *context);
    /* Optional import check. Required when adjudication depends on the last
     * move: rechecking every old stone for fouls would be incorrect. */
    GameResult (*position_result)(const Board *board, const void *context);
    /* Optional: result when the side has no legal choice (default: draw). */
    GameResult (*no_moves_result)(const Board *board, Stone side, const void *context);
    /* Optional exact equivalent of legal(move) && winner(after(move)) == side,
     * on a board BEFORE the move. Allows cheaper queries without adjudicating
     * nonwinning shapes. Neither callback may mutate board/context. */
    int (*is_winning_move)(const Board *board, Move move, Stone side, const void *context);
    /* Optional necessary condition, not a proof or a legality check. When
     * there are no current winning points, every legal move which creates
     * an immediate winning point MUST return true. False prunes VCF work. */
    int (*may_create_threat)(const Board *board, Move move, Stone side, const void *context);
} RuleSet;

int rules_valid(const RuleSet *rules);
int rules_is_legal(const RuleSet *rules, const Board *board, Move move, Stone side);
int rules_is_playable(const RuleSet *rules, const Board *board, Move move, Stone side);
GameResult rules_after_move(const RuleSet *rules, const Board *board, Move move);
/* For position imports/search entry. History-dependent results belong to Game. */
GameResult rules_position_result(const RuleSet *rules, const Board *board);
GameResult rules_no_moves_result(const RuleSet *rules, const Board *board, Stone side);
Stone result_winner(GameResult result);
const char *result_name(GameResult result);

#endif
