#include "search_internal.h"
#include "transposition.h"
#include <stdlib.h>
#include <string.h>

typedef struct { Move move; int priority; } Candidate;
typedef struct { Candidate candidates[GOMOKU_MAX_CELLS]; int count, own_wins, enemy_wins; } MoveList;
typedef struct {
    SearchPosition position;
    SearchBudget budget;
    TranspositionTable table;
    Move principal_move;
    int history[2][GOMOKU_MAX_SIZE][GOMOKU_MAX_SIZE];
    Move killers[AI_MAX_DEPTH + 4][2];
} Search;

SearchLimits ai_default_limits(void)
{
    SearchLimits limits;
    memset(&limits, 0, sizeof(limits));
    limits.max_depth = 6;
    limits.max_candidates = 16;
    limits.tt_mb = 4;
    limits.use_ordering = 1;
    limits.use_incremental = 1;
    limits.vcf_depth = 8;
    limits.vcf_nodes = 1000;
    limits.use_fast_threats = 1;
    limits.use_window_ordering = 1;
    limits.keep_fours = 1;
    return limits;
}

const char *search_stop_name(SearchStop stop)
{
    switch (stop) {
        case AI_STOP_TIME: return "time";
        case AI_STOP_NODES: return "nodes";
        case AI_STOP_TACTIC: return "tactic";
        case AI_STOP_VCF: return "vcf";
        default: return "depth";
    }
}

int budget_check(SearchBudget *budget)
{
    if (budget->aborted) return 1;
    if (budget->limits->time_limit_ms && budget->limits->now_ms(budget->limits->clock_context) -
        budget->started >= budget->limits->time_limit_ms) {
        budget->aborted = 1;
        budget->stop = AI_STOP_TIME;
    }
    return budget->aborted;
}

int budget_enter(SearchBudget *budget)
{
    if (budget_check(budget)) return 0;
    if (budget->limits->node_limit && budget->stats->nodes >= budget->limits->node_limit) {
        budget->aborted = 1;
        budget->stop = AI_STOP_NODES;
        return 0;
    }
    ++budget->stats->nodes;
    return 1;
}

static void generate_moves(Search *search, Stone side, MoveList *list)
{
    SearchPosition *position = &search->position;
    Move wins[GOMOKU_MAX_CELLS], blocks[GOMOKU_MAX_CELLS], fallback = move_none();
    int row, col, i;
    memset(list, 0, sizeof(*list));
    list->own_wins = position_wins(position, side, wins);
    list->enemy_wins = position_wins(position, stone_other(side), blocks);
    if (budget_check(&search->budget)) return;
    if (list->own_wins || list->enemy_wins) {
        Move *forced = list->own_wins ? wins : blocks;
        int count = list->own_wins ? list->own_wins : list->enemy_wins;
        for (i = 0; i < count; ++i)
            if (rules_is_legal(position->rules, &position->board, forced[i], side))
                list->candidates[list->count++].move = forced[i];
        return;
    }
    for (row = 0; row < position->board.size; ++row) {
        if (budget_check(&search->budget)) return;
        for (col = 0; col < position->board.size; ++col) {
            Move move = {row, col};
            if (!rules_is_legal(position->rules, &position->board, move, side)) continue;
            if (fallback.row < 0) fallback = move;
            if (position_nearby(position, move)) list->candidates[list->count++].move = move;
        }
    }
    if (!list->count && fallback.row >= 0) list->candidates[list->count++].move = fallback;
    search->budget.stats->generated_moves += (uint64_t)list->count;
}

static int compare_candidates(const void *left, const void *right)
{
    const Candidate *a = (const Candidate *)left, *b = (const Candidate *)right;
    if (a->priority != b->priority) return a->priority > b->priority ? -1 : 1;
    if (a->move.row != b->move.row) return a->move.row < b->move.row ? -1 : 1;
    return (a->move.col > b->move.col) - (a->move.col < b->move.col);
}

static void order_moves(Search *search, Stone side, MoveList *list, int ply, Move hash_move)
{
    const SearchLimits *limits = search->budget.limits;
    int i;
    for (i = 0; i < list->count; ++i)
        list->candidates[i].priority = position_move_order(&search->position, list->candidates[i].move, side);
    qsort(list->candidates, (size_t)list->count, sizeof(Candidate), compare_candidates);
    /* Freeze membership before any history-dependent ordering. */
    if (!list->own_wins && !list->enemy_wins && limits->max_candidates && list->count > limits->max_candidates) {
        int kept = limits->max_candidates;
        /* A move that makes a four forces a reply, so the selective cut must
         * not hide it. Legality was established by generate_moves. */
        if (limits->keep_fours)
            for (i = limits->max_candidates; i < list->count; ++i)
                if (evaluate_creates_four(&search->position.board, list->candidates[i].move, side)) {
                    list->candidates[kept++] = list->candidates[i];
                    ++search->budget.stats->kept_fours;
                }
        list->count = kept;
    }
    if (!limits->use_ordering) return;
    for (i = 0; i < list->count; ++i) {
        Move move = list->candidates[i].move;
        int priority = list->candidates[i].priority + search->history[side - 1][move.row][move.col];
        if (move_equal(move, search->killers[ply][1])) priority += 1000000;
        if (move_equal(move, search->killers[ply][0])) priority += 2000000;
        if (move_equal(move, hash_move)) priority += 4000000;
        if (!ply && move_equal(move, search->principal_move)) priority += 8000000;
        list->candidates[i].priority = priority;
    }
    qsort(list->candidates, (size_t)list->count, sizeof(Candidate), compare_candidates);
}

static int terminal_score(GameResult result, Stone side, int ply)
{
    Stone winner = result_winner(result);
    return winner == STONE_EMPTY ? 0 : winner == side ? AI_MATE_SCORE - ply : -AI_MATE_SCORE + ply;
}

static int negamax(Search *search, Stone side, int depth, int alpha, int beta,
                   int ply, int extensions, Move *best_move)
{
    MoveList list;
    Move hash_move = move_none();
    SearchPosition *position = &search->position;
    SearchResult *stats = search->budget.stats;
    const TTEntry *entry;
    uint64_t key = position_key(position, side);
    int i, score, original_alpha = alpha, best = -AI_MATE_SCORE;
    if (!budget_enter(&search->budget)) return 0;
    if (search->table.count) ++stats->tt_probes;
    entry = tt_lookup(&search->table, key);
    if (entry) {
        ++stats->tt_hits;
        if (rules_is_legal(position->rules, &position->board, entry->move, side)) hash_move = entry->move;
        /* Strict depth/extension matching keeps fixed-depth comparison meaningful. */
        if (entry->depth == depth && entry->extensions == extensions &&
            (hash_move.row >= 0 || depth <= 0)) {
            score = tt_score(entry, ply);
            if (entry->bound == TT_EXACT || (entry->bound == TT_LOWER && score >= beta) ||
                (entry->bound == TT_UPPER && score <= alpha)) {
                if (hash_move.row >= 0) *best_move = hash_move;
                ++stats->tt_cutoffs;
                return score;
            }
        }
    }
    generate_moves(search, side, &list);
    if (search->budget.aborted) return 0;
    if (list.own_wins) {
        *best_move = list.candidates[0].move;
        best = AI_MATE_SCORE - ply - 1;
        goto exact;
    }
    if (list.enemy_wins > 1 || (list.enemy_wins && !list.count)) {
        if (list.count) *best_move = list.candidates[0].move;
        best = -AI_MATE_SCORE + ply + 2;
        goto exact;
    }
    if (!list.count) {
        best = terminal_score(rules_no_moves_result(position->rules, &position->board, side), side, ply);
        goto exact;
    }
    if (depth <= 0 && (!list.enemy_wins || extensions == 0)) {
        best = position_evaluate(position, side);
        goto exact;
    }
    order_moves(search, side, &list, ply, hash_move);
    for (i = 0; i < list.count; ++i) {
        Move move = list.candidates[i].move, child_best = move_none();
        PositionUndo undo;
        GameResult result;
        if (budget_check(&search->budget)) return 0;
        position_make(position, move, side, &undo);
        result = rules_after_move(position->rules, &position->board, move);
        score = result != GAME_ONGOING ? terminal_score(result, side, ply + 1) :
            -negamax(search, stone_other(side), depth - 1, -beta, -alpha,
                     ply + 1, extensions - (depth <= 0), &child_best);
        position_unmake(position, &undo);
        if (search->budget.aborted) return 0;
        if (score > best) { best = score; *best_move = move; }
        if (score > alpha) alpha = score;
        if (alpha >= beta) {
            int *history = &search->history[side - 1][move.row][move.col];
            ++stats->beta_cutoffs;
            *history += (depth > 0 ? depth * depth : 1);
            if (*history > 100000) *history /= 2;
            if (!move_equal(search->killers[ply][0], move)) {
                search->killers[ply][1] = search->killers[ply][0];
                search->killers[ply][0] = move;
            }
            break;
        }
    }
    tt_store(&search->table, key, depth, extensions, ply, best,
             best <= original_alpha ? TT_UPPER : best >= beta ? TT_LOWER : TT_EXACT, *best_move);
    return best;
exact:
    tt_store(&search->table, key, depth, extensions, ply, best, TT_EXACT, *best_move);
    return best;
}

static int valid_limits(const SearchLimits *limits)
{
    return limits && limits->max_depth >= 1 && limits->max_depth <= AI_MAX_DEPTH &&
        limits->max_candidates >= 0 && limits->max_candidates <= GOMOKU_MAX_CELLS &&
        (!limits->time_limit_ms || limits->now_ms) && limits->tt_mb >= 0 && limits->tt_mb <= 256 &&
        (limits->use_ordering == 0 || limits->use_ordering == 1) &&
        (limits->use_incremental == 0 || limits->use_incremental == 1) &&
        limits->vcf_depth >= 0 && limits->vcf_depth <= AI_MAX_VCF_DEPTH &&
        (limits->use_fast_threats == 0 || limits->use_fast_threats == 1) &&
        (limits->use_window_ordering == 0 || limits->use_window_ordering == 1) &&
        (limits->keep_fours == 0 || limits->keep_fours == 1);
}

AIStatus ai_choose_move(const Board *board, Stone side, const RuleSet *rules,
                        const SearchLimits *limits, const EvaluationWeights *weights,
                        SearchResult *result)
{
    Search search;
    EvaluationWeights defaults = evaluation_default_weights();
    int row, col, depth, own_stones = 0, fallback_priority = -AI_MATE_SCORE;
    if (!result) return AI_INVALID_ARGUMENT;
    memset(result, 0, sizeof(*result));
    result->move = move_none();
    result->vcf_status = VCF_DISABLED;
    if (!board || board->size < GOMOKU_MIN_SIZE || board->size > GOMOKU_MAX_SIZE ||
        stone_other(side) == STONE_EMPTY || !rules_valid(rules) || !valid_limits(limits)) return AI_INVALID_ARGUMENT;
    memset(&search, 0, sizeof(search));
    search.budget.limits = limits;
    search.budget.stats = result;
    search.principal_move = move_none();
    for (row = 0; row < AI_MAX_DEPTH + 4; ++row)
        search.killers[row][0] = search.killers[row][1] = move_none();
    if (limits->now_ms) search.budget.started = limits->now_ms(limits->clock_context);
    if (rules_position_result(rules, board) != GAME_ONGOING) return AI_NO_MOVE;
    /* Establish a legal answer before interruptible work. */
    for (row = 0; row < board->size; ++row)
        for (col = 0; col < board->size; ++col) {
            Move move = {row, col};
            int priority;
            own_stones += board_at(board, move) == side;
            if (!rules_is_legal(rules, board, move, side)) continue;
            priority = limits->use_window_ordering ?
                evaluate_move_order_windows(board, move, side, weights ? weights : &defaults) :
                evaluate_move_order(board, move, side, weights ? weights : &defaults);
            if (result->move.row < 0 || priority > fallback_priority) {
                result->move = move;
                fallback_priority = priority;
            }
        }
    if (result->move.row < 0) return AI_NO_MOVE;
    position_init(&search.position, board, rules, weights ? weights : &defaults,
                  limits->use_incremental, limits->use_fast_threats, result);
    search.position.window_ordering = limits->use_window_ordering;
    result->score = position_evaluate(&search.position, side);
    tt_init(&search.table, limits->tt_mb);
    result->tt_bytes = search.table.count * sizeof(TTEntry);
    if (own_stones >= 3 && limits->vcf_depth && limits->vcf_nodes && !budget_check(&search.budget)) {
        uint64_t cap = limits->vcf_nodes, time_cap = 0;
        VcfResult proof;
        if (limits->node_limit && cap > limits->node_limit / 4) cap = limits->node_limit / 4;
        if (limits->time_limit_ms) {
            uint64_t elapsed = limits->now_ms(limits->clock_context) - search.budget.started;
            if (elapsed < limits->time_limit_ms) time_cap = (limits->time_limit_ms - elapsed) / 4;
            if (!time_cap) cap = 0;
        }
        if (cap) {
            vcf_search(&search.position, side, &search.budget, limits->vcf_depth, cap, time_cap, &proof);
            result->vcf_status = proof.status;
            result->vcf_nodes = proof.nodes;
            if (proof.status == VCF_WIN) {
                result->move = proof.line[0];
                result->score = AI_MATE_SCORE - proof.length;
                result->pv_length = proof.length;
                memcpy(result->pv, proof.line, (size_t)proof.length * sizeof(Move));
                search.budget.stop = AI_STOP_VCF;
                goto done;
            }
        }
    }
    for (depth = 1; depth <= limits->max_depth; ++depth) {
        Move best = result->move;
        int score = negamax(&search, side, depth, -AI_MATE_SCORE, AI_MATE_SCORE, 0, 2, &best);
        if (search.budget.aborted) break;
        result->move = best;
        result->score = score;
        result->completed_depth = depth;
        search.principal_move = best;
        if (score > AI_MATE_SCORE / 2 || score < -AI_MATE_SCORE / 2) {
            search.budget.stop = AI_STOP_TACTIC;
            break;
        }
    }
done:
    result->stop = search.budget.stop;
    if (limits->now_ms) result->elapsed_ms = limits->now_ms(limits->clock_context) - search.budget.started;
    tt_destroy(&search.table);
    return AI_OK;
}

AIStatus ai_find_vcf(const Board *board, Stone side, const RuleSet *rules,
                     const SearchLimits *limits, VcfResult *result)
{
    SearchPosition position;
    SearchResult stats;
    SearchBudget budget;
    EvaluationWeights weights = evaluation_default_weights();
    if (!result) return AI_INVALID_ARGUMENT;
    memset(result, 0, sizeof(*result));
    if (!board || board->size < GOMOKU_MIN_SIZE || board->size > GOMOKU_MAX_SIZE ||
        stone_other(side) == STONE_EMPTY || !rules_valid(rules) || !valid_limits(limits)) return AI_INVALID_ARGUMENT;
    if (rules_position_result(rules, board) != GAME_ONGOING) return AI_NO_MOVE;
    memset(&stats, 0, sizeof(stats));
    memset(&budget, 0, sizeof(budget));
    budget.limits = limits;
    budget.stats = &stats;
    if (limits->now_ms) budget.started = limits->now_ms(limits->clock_context);
    position_init(&position, board, rules, &weights, limits->use_incremental, limits->use_fast_threats, &stats);
    position.window_ordering = limits->use_window_ordering;
    vcf_search(&position, side, &budget, limits->vcf_depth, limits->vcf_nodes, 0, result);
    return AI_OK;
}
