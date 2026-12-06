#include "search_internal.h"
#include "transposition.h"
#include <stdlib.h>
#include <string.h>

#define AI_MAX_REJECTIONS 4
#define AI_MAX_VCT_REJECTIONS 8
#define AI_VERIFY_VCF_DEPTH 8
#define AI_VERIFY_VCF_NODES 20000

typedef struct { Move move; int priority; } Candidate;
typedef struct { Candidate candidates[GOMOKU_MAX_CELLS]; int count, own_wins, enemy_wins; } MoveList;
typedef struct {
    SearchPosition position;
    SearchBudget budget;
    TranspositionTable table;
    Move principal_move;
    int history[2][GOMOKU_MAX_SIZE][GOMOKU_MAX_SIZE];
    Move killers[AI_MAX_DEPTH + 4][2];
    /* Root moves whose claimed win was refuted by an opponent VCF. */
    Move excluded[AI_MAX_REJECTIONS + AI_MAX_VCT_REJECTIONS];
    int refutation_length[AI_MAX_REJECTIONS + AI_MAX_VCT_REJECTIONS], excluded_count, root_exhausted;
    /* Last root move after which the opponent's forcing search found nothing. */
    Move safe_move;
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
    limits.verify_wins = 1;
    limits.vct_nodes = 10000;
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
            /* The cheap neighbourhood test goes first: legality can be a
             * recursive forbidden-move check. */
            if (!position_nearby(position, move)) continue;
            if (!rules_is_legal(position->rules, &position->board, move, side)) continue;
            list->candidates[list->count++].move = move;
        }
    }
    /* No legal point near the stones: fall back to the first legal point anywhere. */
    for (row = 0; !list->count && fallback.row < 0 && row < position->board.size; ++row) {
        if (budget_check(&search->budget)) return;
        for (col = 0; col < position->board.size; ++col) {
            Move move = {row, col};
            if (rules_is_legal(position->rules, &position->board, move, side)) { fallback = move; break; }
        }
    }
    if (!list->count && fallback.row >= 0) list->candidates[list->count++].move = fallback;
    search->budget.stats->generated_moves += (uint64_t)list->count;
}

static int root_excluded(const Search *search, Move move)
{
    int i;
    for (i = 0; i < search->excluded_count; ++i)
        if (move_equal(search->excluded[i], move)) return 1;
    return 0;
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
    if (!ply && search->excluded_count && !list.own_wins) {
        int kept = 0;
        for (i = 0; i < list.count; ++i)
            if (!root_excluded(search, list.candidates[i].move)) list.candidates[kept++] = list.candidates[i];
        if (!kept && list.count) {
            search->root_exhausted = 1;
            return -AI_MATE_SCORE;
        }
        list.count = kept;
    }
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
        (limits->keep_fours == 0 || limits->keep_fours == 1) &&
        (limits->verify_wins == 0 || limits->verify_wins == 1) &&
        (limits->use_nn == 0 || limits->use_nn == 1) &&
        limits->vct_depth >= 0 && limits->vct_depth <= AI_MAX_VCF_DEPTH;
}

/* Node and time allowance of one forcing search; 0 when nothing is left. */
static uint64_t vct_allowance(const Search *search, uint64_t *time_cap)
{
    const SearchLimits *limits = search->budget.limits;
    uint64_t cap = limits->vct_nodes;
    *time_cap = 0;
    if (limits->node_limit && cap > limits->node_limit / 4) cap = limits->node_limit / 4;
    if (limits->time_limit_ms) {
        uint64_t elapsed = limits->now_ms(limits->clock_context) - search->budget.started;
        if (elapsed >= limits->time_limit_ms) return 0;
        *time_cap = (limits->time_limit_ms - elapsed) / 4;
        if (!*time_cap) return 0;
    }
    return cap;
}

/* Does the opponent have a forcing win (fours and open threes) after side
 * plays move? Anything short of a found win accepts the move. */
static int loses_to_vct(Search *search, Stone side, Move move, int *length)
{
    SearchPosition *position = &search->position;
    PositionUndo undo;
    VcfResult proof;
    uint64_t time_cap, cap = vct_allowance(search, &time_cap);
    int lost = 0;
    if (!cap) return 0;
    position_make(position, move, side, &undo);
    if (rules_after_move(position->rules, &position->board, move) == GAME_ONGOING) {
        vct_search(position, stone_other(side), &search->budget, search->budget.limits->vct_depth,
                   cap, time_cap, &proof);
        search->budget.stats->vct_nodes += proof.nodes;
        if (proof.status == VCF_WIN) {
            lost = 1;
            *length = proof.length;
        }
    }
    position_unmake(position, &undo);
    return lost;
}

/* Does the opponent have a proven VCF after side plays move? Leaves the
 * position unchanged. Anything short of a proof (not found, budget, rules
 * without VCF support) accepts the move. */
static int refuted_by_vcf(Search *search, Stone side, Move move, int *length)
{
    const SearchLimits *limits = search->budget.limits;
    SearchPosition *position = &search->position;
    PositionUndo undo;
    VcfResult proof;
    uint64_t time_cap = 0;
    int refuted = 0;
    if (limits->time_limit_ms) {
        uint64_t elapsed = limits->now_ms(limits->clock_context) - search->budget.started;
        if (elapsed >= limits->time_limit_ms) return 0;
        time_cap = (limits->time_limit_ms - elapsed) / 4;
        if (!time_cap) return 0;
    }
    position_make(position, move, side, &undo);
    if (rules_after_move(position->rules, &position->board, move) == GAME_ONGOING) {
        vcf_search(position, stone_other(side), &search->budget, AI_VERIFY_VCF_DEPTH,
                   AI_VERIFY_VCF_NODES, time_cap, &proof);
        search->budget.stats->vcf_nodes += proof.nodes;
        if (proof.status == VCF_WIN) {
            refuted = 1;
            *length = proof.length;
        }
    }
    position_unmake(position, &undo);
    return refuted;
}

/* Best statically ordered legal move that has not been refuted. */
static Move unrefuted_fallback(Search *search, Stone side)
{
    SearchPosition *position = &search->position;
    Move best = move_none();
    int row, col, best_priority = 0;
    for (row = 0; row < position->board.size; ++row)
        for (col = 0; col < position->board.size; ++col) {
            Move move = {row, col};
            int priority;
            if (root_excluded(search, move) || !rules_is_legal(position->rules, &position->board, move, side)) continue;
            priority = position_move_order(position, move, side);
            if (best.row < 0 || priority > best_priority) {
                best = move;
                best_priority = priority;
            }
        }
    return best;
}

/* Every acceptable root move is refuted (or the cap is reached): play the
 * refuted move that holds out longest and report it as the loss it is. */
static void resign_to_longest(const Search *search, SearchResult *result)
{
    int i, longest = 0;
    for (i = 1; i < search->excluded_count; ++i)
        if (search->refutation_length[i] > search->refutation_length[longest]) longest = i;
    result->move = search->excluded[longest];
    result->score = -(AI_MATE_SCORE - search->refutation_length[longest] - 1);
    result->pv_length = 0;
}

/* Root moves are exhausted or a rejection cap is reached. A forcing-search
 * rejection is evidence, not a proof, so then the score stays an estimate. */
static void give_up(Search *search, Stone side, SearchResult *result)
{
    resign_to_longest(search, result);
    if (result->vct_rejections) result->score = position_evaluate(&search->position, side);
    search->budget.stop = AI_STOP_TACTIC;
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
    search.safe_move = move_none();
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
    if (limits->use_nn) position_enable_nn(&search.position);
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
    if (own_stones >= 2 && limits->vct_depth && !budget_check(&search.budget)) {
        VcfResult proof;
        uint64_t time_cap, cap = vct_allowance(&search, &time_cap);
        int length = 0;
        if (cap) {
            vct_search(&search.position, side, &search.budget, limits->vct_depth, cap, time_cap, &proof);
            result->vct_nodes += proof.nodes;
            /* The forcing search is not a proof: at least rule out a four sequence in reply. */
            if (proof.status == VCF_WIN && !refuted_by_vcf(&search, side, proof.line[0], &length) &&
                !search.budget.aborted) {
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
        int length = 0;
        if (search.budget.aborted) break;
        if (search.root_exhausted) {
            give_up(&search, side, result);
            break;
        }
        result->move = best;
        result->score = score;
        result->completed_depth = depth;
        search.principal_move = best;
        if (score > AI_MATE_SCORE / 2) {
            /* A selective search is not a proof: before trusting the win,
             * make sure the opponent has no forced four sequence in reply. */
            if (limits->verify_wins && refuted_by_vcf(&search, side, best, &length)) {
                Move fallback;
                search.excluded[search.excluded_count] = best;
                search.refutation_length[search.excluded_count++] = length;
                ++result->verify_rejections;
                fallback = unrefuted_fallback(&search, side);
                if (result->verify_rejections == AI_MAX_REJECTIONS || fallback.row < 0) {
                    give_up(&search, side, result);
                    break;
                }
                tt_clear(&search.table);
                search.principal_move = move_none();
                result->move = fallback;
                result->score = position_evaluate(&search.position, side);
                result->completed_depth = 0;
                depth = 0;
                continue;
            }
            search.budget.stop = AI_STOP_TACTIC;
            break;
        }
        /* A losing score is no reason to stop: deeper iterations look for
         * the longest resistance. Without verification keep v0.5.2 behavior. */
        if (score < -AI_MATE_SCORE / 2 && !limits->verify_wins) {
            search.budget.stop = AI_STOP_TACTIC;
            break;
        }
        /* Before settling on a move, make sure it does not hand the opponent
         * a forcing win the fixed-depth search cannot see. Each distinct
         * best move is checked once. */
        if (limits->vct_depth && score >= -AI_MATE_SCORE / 2 && !move_equal(best, search.safe_move)) {
            if (loses_to_vct(&search, side, best, &length)) {
                Move fallback;
                search.excluded[search.excluded_count] = best;
                search.refutation_length[search.excluded_count++] = length;
                ++result->vct_rejections;
                fallback = unrefuted_fallback(&search, side);
                if (result->vct_rejections == AI_MAX_VCT_REJECTIONS || fallback.row < 0) {
                    give_up(&search, side, result);
                    break;
                }
                tt_clear(&search.table);
                search.principal_move = move_none();
                result->move = fallback;
                result->score = position_evaluate(&search.position, side);
                result->completed_depth = 0;
                depth = 0;
                continue;
            }
            if (search.budget.aborted) break;
            search.safe_move = best;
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
    if (limits->use_nn) position_enable_nn(&position);
    vcf_search(&position, side, &budget, limits->vcf_depth, limits->vcf_nodes, 0, result);
    return AI_OK;
}
