/* Forcing search with fours and open threes (VCT).
 *
 * The attacker only plays moves after which it threatens to win: it has a
 * winning point (a four) or a move that makes two winning points (an open
 * three). The defender only answers with moves that can meet the threat, or
 * with fours of its own. A win is reported when every such answer loses.
 *
 * The answer set is not proven complete (the defender might, for instance,
 * turn the attacker's key point into a forbidden one), so a reported win is
 * strong evidence, not a proof. Callers treat it accordingly. */
#include "search_internal.h"
#include <stdlib.h>
#include <string.h>

#define VCT_TABLE_BITS 17

typedef struct { Move move; int score; } Attack;
/* An attack node that was searched to `depth` attacker moves without a win. */
typedef struct { uint64_t key; int depth; } Failure;
typedef struct {
    SearchPosition *position;
    SearchBudget *budget;
    uint64_t nodes, node_cap, started, time_cap;
    Failure *failures; /* NULL when the allocation failed: the search still works. */
} Vct;

static VcfStatus attack(Vct *search, Stone side, int depth, VcfResult *proof);

static int stopped(Vct *search)
{
    const SearchLimits *limits = search->budget->limits;
    if (search->nodes >= search->node_cap || budget_check(search->budget)) return 1;
    return search->time_cap && limits->now_ms(limits->clock_context) - search->started >= search->time_cap;
}

static int attack_order(const void *left, const void *right)
{
    const Attack *a = (const Attack *)left, *b = (const Attack *)right;
    if (a->score != b->score) return a->score > b->score ? -1 : 1;
    if (a->move.row != b->move.row) return a->move.row < b->move.row ? -1 : 1;
    return (a->move.col > b->move.col) - (a->move.col < b->move.col);
}

static int cell(const SearchPosition *position, Move move) { return move.row * position->board.size + move.col; }

static void add_answer(const SearchPosition *position, Move move, unsigned char *listed, Move *answers, int *count)
{
    if (listed[cell(position, move)]) return;
    listed[cell(position, move)] = 1;
    answers[(*count)++] = move;
}

/* Moves of side that make two winning points (an open four), and the
 * winning points each of them makes. Returns the number of such moves. */
static int open_four_moves(Vct *search, Stone side, unsigned char *listed, Move *answers, int *count)
{
    SearchPosition *position = search->position;
    Move wins[GOMOKU_MAX_CELLS];
    int row, col, i, found = 0;
    for (row = 0; row < position->board.size; ++row)
        for (col = 0; col < position->board.size; ++col) {
            Move move = {row, col};
            PositionUndo undo;
            int made;
            /* Shape first: only a move with two completion points can make two winning points. */
            if (evaluate_four_points(&position->board, move, side) < 2 ||
                !rules_is_legal(position->rules, &position->board, move, side)) continue;
            position_make(position, move, side, &undo);
            made = position_wins(position, side, wins);
            position_unmake(position, &undo);
            if (made < 2) continue;
            ++found;
            add_answer(position, move, listed, answers, count);
            for (i = 0; i < made; ++i) add_answer(position, wins[i], listed, answers, count);
        }
    return found;
}

static Move any_legal(SearchPosition *position, Stone side)
{
    int row, col;
    for (row = 0; row < position->board.size; ++row)
        for (col = 0; col < position->board.size; ++col) {
            Move move = {row, col};
            if (rules_is_legal(position->rules, &position->board, move, side)) return move;
        }
    return move_none();
}

static void prepend(VcfResult *proof, Move move, const VcfResult *rest)
{
    int length = rest->length < AI_MAX_PV - 1 ? rest->length : AI_MAX_PV - 1;
    proof->line[0] = move;
    memcpy(proof->line + 1, rest->line, (size_t)length * sizeof(Move));
    proof->length = length + 1;
}

/* The attacker has just moved. VCF_WIN when every answer of the defender loses. */
static VcfStatus defend(Vct *search, Stone defender, int depth, VcfResult *proof)
{
    SearchPosition *position = search->position;
    Stone attacker = stone_other(defender);
    Move wins[GOMOKU_MAX_CELLS], answers[GOMOKU_MAX_CELLS];
    unsigned char listed[GOMOKU_MAX_CELLS] = {0};
    VcfResult longest;
    int count, answer_count = 0, tried = 0, i, row, col;
    if (stopped(search) || !budget_enter(search->budget)) return VCF_UNKNOWN;
    ++search->nodes;
    if (position_wins(position, defender, wins)) return VCF_NOT_FOUND;
    count = position_wins(position, attacker, wins);
    if (count) {
        int block = -1;
        for (i = 0; i < count && block < 0; ++i)
            if (rules_is_legal(position->rules, &position->board, wins[i], defender)) block = i;
        if (count > 1 || block < 0) {
            /* Two winning points, or a block the defender may not play. */
            Move reply = block >= 0 ? wins[block] : any_legal(position, defender);
            if (reply.row < 0) return VCF_UNKNOWN;
            proof->line[0] = reply;
            proof->line[1] = wins[block == 0 ? 1 : 0];
            proof->length = 2;
            return VCF_WIN;
        }
        answers[answer_count++] = wins[block];
    } else {
        if (!open_four_moves(search, attacker, listed, answers, &answer_count)) return VCF_NOT_FOUND;
        /* Fours of the defender take the initiative back for a move. */
        for (row = 0; row < position->board.size; ++row)
            for (col = 0; col < position->board.size; ++col) {
                Move move = {row, col};
                if (evaluate_creates_four(&position->board, move, defender))
                    add_answer(position, move, listed, answers, &answer_count);
            }
    }
    /* Try the most promising defences first: one that holds ends the node. */
    if (answer_count > 1) {
        Attack ordered[GOMOKU_MAX_CELLS];
        for (i = 0; i < answer_count; ++i) {
            ordered[i].move = answers[i];
            ordered[i].score = position_move_order(position, answers[i], defender);
        }
        qsort(ordered, (size_t)answer_count, sizeof(Attack), attack_order);
        for (i = 0; i < answer_count; ++i) answers[i] = ordered[i].move;
    }
    memset(&longest, 0, sizeof(longest));
    for (i = 0; i < answer_count; ++i) {
        PositionUndo undo;
        VcfResult child;
        VcfStatus status = VCF_NOT_FOUND;
        if (!rules_is_legal(position->rules, &position->board, answers[i], defender)) continue;
        if (stopped(search)) return VCF_UNKNOWN;
        ++tried;
        memset(&child, 0, sizeof(child));
        position_make(position, answers[i], defender, &undo);
        if (rules_after_move(position->rules, &position->board, answers[i]) == GAME_ONGOING)
            status = attack(search, attacker, depth - 1, &child);
        position_unmake(position, &undo);
        if (status != VCF_WIN) return status;
        if (child.length >= longest.length) prepend(&longest, answers[i], &child);
    }
    if (!tried) return VCF_UNKNOWN;
    *proof = longest;
    return VCF_WIN;
}

static VcfStatus attack(Vct *search, Stone side, int depth, VcfResult *proof)
{
    SearchPosition *position = search->position;
    Stone other = stone_other(side);
    Move wins[GOMOKU_MAX_CELLS];
    Attack attacks[GOMOKU_MAX_CELLS];
    Failure *failure;
    uint64_t key;
    int enemy_count, count = 0, row, col, i, unknown = 0;
    if (stopped(search) || !budget_enter(search->budget)) return VCF_UNKNOWN;
    ++search->nodes;
    if (position_wins(position, side, wins)) {
        proof->line[0] = wins[0];
        proof->length = 1;
        return VCF_WIN;
    }
    if (depth <= 0) return VCF_NOT_FOUND;
    /* Stones are only ever added, so a position never repeats along a line
     * and a failure found earlier holds wherever the position recurs. */
    key = position_key(position, side) | 1u;
    failure = search->failures ? &search->failures[(key >> 8) & ((1u << VCT_TABLE_BITS) - 1)] : NULL;
    if (failure && failure->key == key && failure->depth >= depth) return VCF_NOT_FOUND;
    enemy_count = position_wins(position, other, wins);
    if (enemy_count > 1) return VCF_NOT_FOUND;
    for (row = 0; row < position->board.size; ++row)
        for (col = 0; col < position->board.size; ++col) {
            Move move = {row, col};
            int four;
            if (enemy_count) {
                /* A forced block; it counts as an attack when older threats survive it. */
                if (!move_equal(move, wins[0])) continue;
                four = 1;
            } else {
                if (board_at(&position->board, move) != STONE_EMPTY || !position_nearby(position, move)) continue;
                four = evaluate_creates_four(&position->board, move, side);
                /* With one attacker move left only a four can still win. */
                if (!four && (depth < 2 || !evaluate_creates_open_three(&position->board, move, side))) continue;
            }
            if (!rules_is_legal(position->rules, &position->board, move, side)) continue;
            attacks[count].move = move;
            attacks[count++].score = position_move_order(position, move, side) + (four ? 1 << 28 : 0);
        }
    qsort(attacks, (size_t)count, sizeof(Attack), attack_order);
    for (i = 0; i < count; ++i) {
        PositionUndo undo;
        VcfResult child;
        VcfStatus status;
        if (stopped(search)) return VCF_UNKNOWN;
        memset(&child, 0, sizeof(child));
        position_make(position, attacks[i].move, side, &undo);
        /* Answering the defender's four is not a free attacking move, so it does not use up depth. */
        status = defend(search, other, enemy_count ? depth + 1 : depth, &child);
        position_unmake(position, &undo);
        if (status == VCF_WIN) {
            prepend(proof, attacks[i].move, &child);
            return VCF_WIN;
        }
        if (status == VCF_UNKNOWN) unknown = 1;
    }
    if (unknown) return VCF_UNKNOWN;
    if (failure && (failure->key != key || failure->depth < depth)) {
        failure->key = key;
        failure->depth = depth;
    }
    return VCF_NOT_FOUND;
}

void vct_search(SearchPosition *position, Stone side, SearchBudget *budget,
                int depth, uint64_t node_cap, uint64_t time_cap_ms, VcfResult *result)
{
    Vct search;
    int level;
    memset(result, 0, sizeof(*result));
    if (!depth || !node_cap) { result->status = VCF_DISABLED; return; }
    if (!(position->rules->capabilities & (RULES_LOCAL_LINES | RULES_STABLE_WIN_POINTS))) {
        result->status = VCF_UNSUPPORTED;
        return;
    }
    memset(&search, 0, sizeof(search));
    search.position = position;
    search.budget = budget;
    search.node_cap = node_cap;
    search.time_cap = time_cap_ms;
    if (budget->limits->now_ms) search.started = budget->limits->now_ms(budget->limits->clock_context);
    search.failures = (Failure *)calloc((size_t)1 << VCT_TABLE_BITS, sizeof(Failure));
    /* Short wins first: a deep search spends its whole budget before it gets to them. */
    for (level = 1; level <= depth; ++level) {
        result->status = attack(&search, side, level, result);
        if (result->status != VCF_NOT_FOUND) break;
    }
    free(search.failures);
    result->nodes = search.nodes;
    if (result->status != VCF_WIN) result->length = 0;
}
