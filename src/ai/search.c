#include "search_internal.h"
#include "transposition.h"
#include "external_book.h"
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#endif

#define AI_MAX_REJECTIONS 4
#define AI_MAX_VCT_REJECTIONS 12
#define AI_VERIFY_VCF_DEPTH 8
#define AI_VERIFY_VCF_NODES 20000
#define AI_MAX_PLY (AI_MAX_DEPTH + 48)
#define AI_MAX_THREADS 16

typedef struct { Move move; int priority; } Candidate;
typedef struct { Candidate candidates[GOMOKU_MAX_CELLS]; int count, own_wins, enemy_wins, truncated; } MoveList;
typedef struct {
    Move excluded[AI_MAX_REJECTIONS + AI_MAX_VCT_REJECTIONS];
    volatile int excluded_count;
} SmpSharedExcluded;

typedef struct {
    SearchPosition position;
    SearchBudget budget;
    TranspositionTable *table;
    Move principal_move;
    int worker_id;
    int history[2][GOMOKU_MAX_SIZE][GOMOKU_MAX_SIZE];
    Move killers[AI_MAX_PLY][2];
    int eval_stack[AI_MAX_PLY];
    Move countermove[2][GOMOKU_MAX_SIZE][GOMOKU_MAX_SIZE];
    /* Root moves whose claimed win was refuted by an opponent VCF or VCT. */
    Move excluded[AI_MAX_REJECTIONS + AI_MAX_VCT_REJECTIONS];
    int refutation_length[AI_MAX_REJECTIONS + AI_MAX_VCT_REJECTIONS], excluded_count, root_exhausted;
    /* Shared pointer so SMP workers immediately skip root moves rejected by main thread's VCT guard. */
    SmpSharedExcluded *shared_excluded;
    /* Opponent VCT attack hotspots fed back to prioritize root counter-defense moves. */
    int root_defense_bonus[GOMOKU_MAX_SIZE][GOMOKU_MAX_SIZE];
    /* Last root move cleared by defensive VCT check. */
    Move safe_move;
    int safe_move_proven;        /* 1 = VCF_NOT_FOUND (fully proved safe); 0 = VCF_UNKNOWN (eligible for 1 deeper recheck). */
    int safe_move_checked_depth; /* Depth at which safe_move was last checked. */
    int safe_move_rechecked;     /* Limit to at most 1 deeper recheck per distinct move. */
} Search;

typedef struct {
    TranspositionTable table;
    int tt_mb, board_size, max_candidates, use_nn, use_window_ordering, keep_fours, use_fast_threats;
    unsigned rules_capabilities;
    const void *rules_context;
    char rules_name[32];
    EvaluationWeights weights;
    int registered_cleanup;
} PersistentTT;

static PersistentTT persistent_tt;
static VctTable *persistent_worker_vct_table;
static int persistent_worker_vct_cleanup_registered;

static void persistent_worker_vct_cleanup(void)
{
    vct_table_destroy(persistent_worker_vct_table);
    persistent_worker_vct_table = NULL;
}

static VctTable *acquire_persistent_vct_table(void)
{
    if (!persistent_worker_vct_table) {
        persistent_worker_vct_table = vct_table_create();
        if (!persistent_worker_vct_cleanup_registered) {
            atexit(persistent_worker_vct_cleanup);
            persistent_worker_vct_cleanup_registered = 1;
        }
    }
    return persistent_worker_vct_table;
}

static void persistent_tt_cleanup(void)
{
    tt_destroy(&persistent_tt.table);
}

static TranspositionTable *acquire_persistent_tt(const Board *board, const RuleSet *rules,
                                                 const SearchLimits *limits, const EvaluationWeights *weights)
{
    const char *rname = rules->name ? rules->name : "";
    int same_config = persistent_tt.table.buckets != NULL &&
        persistent_tt.tt_mb == limits->tt_mb &&
        persistent_tt.board_size == board->size &&
        persistent_tt.max_candidates == limits->max_candidates &&
        persistent_tt.use_nn == limits->use_nn &&
        persistent_tt.use_window_ordering == limits->use_window_ordering &&
        persistent_tt.keep_fours == limits->keep_fours &&
        persistent_tt.use_fast_threats == limits->use_fast_threats &&
        persistent_tt.rules_capabilities == rules->capabilities &&
        persistent_tt.rules_context == rules->context &&
        strncmp(persistent_tt.rules_name, rname, sizeof(persistent_tt.rules_name) - 1) == 0 &&
        (limits->use_nn || memcmp(&persistent_tt.weights, weights, sizeof(*weights)) == 0);
    if (!persistent_tt.registered_cleanup) {
        atexit(persistent_tt_cleanup);
        persistent_tt.registered_cleanup = 1;
    }
    if (persistent_tt.tt_mb != limits->tt_mb || !persistent_tt.table.buckets) {
        tt_destroy(&persistent_tt.table);
        tt_init(&persistent_tt.table, limits->tt_mb);
        same_config = 0;
    }
    if (!same_config || board->move_count <= 2) {
        tt_clear(&persistent_tt.table);
        persistent_tt.tt_mb = limits->tt_mb;
        persistent_tt.board_size = board->size;
        persistent_tt.max_candidates = limits->max_candidates;
        persistent_tt.use_nn = limits->use_nn;
        persistent_tt.use_window_ordering = limits->use_window_ordering;
        persistent_tt.keep_fours = limits->keep_fours;
        persistent_tt.use_fast_threats = limits->use_fast_threats;
        persistent_tt.rules_capabilities = rules->capabilities;
        persistent_tt.rules_context = rules->context;
        strncpy(persistent_tt.rules_name, rname, sizeof(persistent_tt.rules_name) - 1);
        persistent_tt.rules_name[sizeof(persistent_tt.rules_name) - 1] = '\0';
        persistent_tt.weights = *weights;
    } else {
        tt_new_generation(&persistent_tt.table);
    }
    return &persistent_tt.table;
}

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
    limits.threads = 1;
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
    uint64_t limit;
    if (budget->aborted) return 1;
    if (budget->shared_stop && *budget->shared_stop) {
        budget->aborted = 1;
        budget->stop = AI_STOP_TIME;
        return 1;
    }
    limit = budget->soft_limit_ms ? budget->soft_limit_ms : budget->limits->time_limit_ms;
    if (!limit) return 0;
    /* Throttle OS clock syscalls in modern timed search (~0.2ms granularity, zero test impact). */
    if (budget->limits->use_modern_search && !budget->limits->clock_context && limit >= 10u &&
        (++budget->clock_ticks & 255u) != 0)
        return 0;
    if (budget->limits->now_ms(budget->limits->clock_context) - budget->started >= limit) {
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

static int candidate_better(const Candidate *a, const Candidate *b)
{
    if (a->priority != b->priority) return a->priority > b->priority;
    if (a->move.row != b->move.row) return a->move.row < b->move.row;
    return a->move.col < b->move.col;
}

static void sort_candidates(Candidate *items, int count)
{
    static const int gaps[] = {57, 23, 10, 4, 1};
    int g;
    for (g = 0; g < 5; ++g) {
        int gap = gaps[g], i;
        for (i = gap; i < count; ++i) {
            Candidate key = items[i];
            int j = i;
            while (j >= gap && candidate_better(&key, &items[j - gap])) {
                items[j] = items[j - gap];
                j -= gap;
            }
            items[j] = key;
        }
    }
}

static int has_any_legal_move(Search *search, Stone side)
{
    SearchPosition *position = &search->position;
    int size = position->board.size;
    int row, col;
    if (position->board.move_count >= size * size) return 0;
    /* Scan empty cells and return immediately on the first legal one. */
    for (row = 0; row < size; ++row) {
        if (budget_check(&search->budget)) return 1;
        for (col = 0; col < size; ++col) {
            if (position->board.cells[row][col] == STONE_EMPTY) {
                Move move = {row, col};
                if (rules_is_legal(position->rules, &position->board, move, side)) return 1;
            }
        }
    }
    return 0;
}

static int move_creates_four_fast(const SearchPosition *position, Move move, Stone side, int modern)
{
    if (modern && position->use_nn) {
        unsigned bit = side == STONE_BLACK ? NN_FLAG_BLACK_FOUR : NN_FLAG_WHITE_FOUR;
        return (nn_cell_flags(&position->nn, move) & bit) != 0;
    }
    return evaluate_creates_four(&position->board, move, side);
}

static int root_excluded_count(const Search *search);
static int root_excluded(const Search *search, Move move);

static int move_blocks_enemy_lethal_fast(const SearchPosition *position, Move move, Stone side)
{
    if (position->use_nn) {
        Stone enemy = stone_other(side);
        unsigned enemy_of = enemy == STONE_BLACK ? NN_FLAG_BLACK_OPEN_FOUR : NN_FLAG_WHITE_OPEN_FOUR;
        if ((nn_cell_flags(&position->nn, move) & enemy_of) != 0) return 1;
        return nn_cell_has_two_four_points(&position->nn, move, enemy);
    }
    return 0;
}

static int move_creates_open_three_fast(const SearchPosition *position, Move move, Stone side)
{
    if (position->use_nn) {
        unsigned bit = side == STONE_BLACK ? NN_FLAG_BLACK_OPEN_THREE : NN_FLAG_WHITE_OPEN_THREE;
        return (nn_cell_flags(&position->nn, move) & bit) != 0;
    }
    return 0;
}

/* On-demand O(neighbors) check for whether `enemy` already has an immediate open-four
 * or double-four threat on the board (used to guard RFP and NMP against horizon blunders). */
static int enemy_has_open_four_threat(const SearchPosition *position, Stone enemy)
{
    int row, col, size = position->board.size;
    unsigned of_bit = enemy == STONE_BLACK ? NN_FLAG_BLACK_OPEN_FOUR : NN_FLAG_WHITE_OPEN_FOUR;
    unsigned f_bit = enemy == STONE_BLACK ? NN_FLAG_BLACK_FOUR : NN_FLAG_WHITE_FOUR;
    if (!position->use_nn || !position->incremental) return 0;
    for (row = 0; row < size; ++row) {
        const unsigned short *nb_row = position->neighbors + row * GOMOKU_MAX_SIZE;
        for (col = 0; col < size; ++col) {
            Move m;
            unsigned fl;
            if (!nb_row[col] || position->board.cells[row][col] != STONE_EMPTY) continue;
            m.row = row;
            m.col = col;
            fl = nn_cell_flags(&position->nn, m);
            if (fl & of_bit) return 1;
            if ((fl & f_bit) && nn_cell_has_two_four_points(&position->nn, m, enemy)) return 1;
        }
    }
    return 0;
}

/* Combined leaf-node tactical probe: in one O(neighbors) pass checks for an immediate
 * legal open-four / double-four (3-ply mate), and when >=2 own four-points exist runs a
 * zero-NN-overhead quiescence VCF (up to 8 attacker moves / 48 nodes). */
static int leaf_tactical_win(SearchPosition *position, Stone side, SearchBudget *budget,
                             int is_pv, int ply, Move *out_move, int *out_length)
{
    int row, col, size = position->board.size, four_count = 0;
    unsigned f_bit = side == STONE_BLACK ? NN_FLAG_BLACK_FOUR : NN_FLAG_WHITE_FOUR;
    unsigned of_bit = side == STONE_BLACK ? NN_FLAG_BLACK_OPEN_FOUR : NN_FLAG_WHITE_OPEN_FOUR;
    Move wins[GOMOKU_MAX_CELLS];
    if (!position->use_nn || !position->incremental || !position->cache_wins) return 0;
    if (!(position->rules->capabilities & (RULES_LOCAL_LINES | RULES_STABLE_WIN_POINTS))) return 0;
    for (row = 0; row < size; ++row) {
        const unsigned short *nb_row = position->neighbors + row * GOMOKU_MAX_SIZE;
        for (col = 0; col < size; ++col) {
            Move m;
            unsigned fl;
            if (!nb_row[col] || position->board.cells[row][col] != STONE_EMPTY) continue;
            m.row = row;
            m.col = col;
            fl = nn_cell_flags(&position->nn, m);
            if (!(fl & (of_bit | f_bit))) continue;
            ++four_count;
            if (nn_cell_has_two_four_points(&position->nn, m, side) &&
                rules_is_legal(position->rules, &position->board, m, side)) {
                PositionUndo undo;
                int made;
                position_make_vct(position, m, side, &undo);
                made = position_wins(position, side, wins);
                position_unmake_vct(position, &undo);
                if (made >= 2) {
                    if (out_move) *out_move = m;
                    if (out_length) *out_length = 3;
                    return 1;
                }
            }
        }
    }
    if (is_pv && four_count >= 2 && vcf_quick_win(position, side, budget, 10, 64, out_move, out_length))
        return 1;
    (void)ply;
    return 0;
}

static void init_search_heuristics(Search *sp)
{
    int i, r, c;
    for (i = 0; i < AI_MAX_PLY; ++i) {
        sp->killers[i][0] = sp->killers[i][1] = move_none();
        sp->eval_stack[i] = AI_MATE_SCORE;
    }
    for (i = 0; i < 2; ++i)
        for (r = 0; r < GOMOKU_MAX_SIZE; ++r)
            for (c = 0; c < GOMOKU_MAX_SIZE; ++c)
                sp->countermove[i][r][c] = move_none();
}

/* When opponent already holds an open-three / double-four threat (a legal move creating >=2 win
 * points), any non-counter-four reply outside the exact defense intersection loses immediately.
 * Skipping irrelevant quiet moves both slashes branching factor (deepening seldepth) and avoids
 * ~40 unnecessary 5x5 nn_policy evaluations at tactical nodes.
 * For White threats (no fouls), exact on all ply>=1 nodes; for Black threats, apply on non-PV
 * nodes so rare counter-foul traps remain visible along the PV. */
static int try_generate_open_four_defense_moves(Search *search, Stone side, MoveList *list,
                                                int ply, int is_pv)
{
    SearchPosition *position = &search->position;
    Stone enemy = stone_other(side);
    int size = position->board.size;
    unsigned enemy_f = enemy == STONE_BLACK ? NN_FLAG_BLACK_FOUR : NN_FLAG_WHITE_FOUR;
    unsigned own_f = side == STONE_BLACK ? NN_FLAG_BLACK_FOUR : NN_FLAG_WHITE_FOUR;
    Move inter[GOMOKU_MAX_CELLS];
    Move wins[GOMOKU_MAX_CELLS];
    unsigned char added[GOMOKU_MAX_CELLS];
    int inter_count = 0, found = 0, row, col, i;
    if (ply <= 0 || !position->use_nn || !position->incremental || !position->cache_wins) return 0;
    if (!(position->rules->capabilities & (RULES_LOCAL_LINES | RULES_STABLE_WIN_POINTS))) return 0;
    if (enemy == STONE_BLACK && is_pv) return 0;
    for (row = 0; row < size; ++row) {
        const unsigned short *nb_row = position->neighbors + row * GOMOKU_MAX_SIZE;
        for (col = 0; col < size; ++col) {
            Move m;
            PositionUndo undo;
            int made;
            if (!nb_row[col] || position->board.cells[row][col] != STONE_EMPTY) continue;
            m.row = row;
            m.col = col;
            if (!(nn_cell_flags(&position->nn, m) & enemy_f)) continue;
            if (!nn_cell_has_two_four_points(&position->nn, m, enemy)) continue;
            if (!rules_is_legal(position->rules, &position->board, m, enemy)) continue;
            position_make_vct(position, m, enemy, &undo);
            made = position_wins(position, enemy, wins);
            position_unmake_vct(position, &undo);
            if (made < 2) continue;
            if (!found) {
                unsigned char seen[GOMOKU_MAX_CELLS] = {0};
                int midx = m.row * GOMOKU_MAX_SIZE + m.col;
                found = 1;
                seen[midx] = 1;
                inter[inter_count++] = m;
                for (i = 0; i < made; ++i) {
                    int widx = wins[i].row * GOMOKU_MAX_SIZE + wins[i].col;
                    if (!seen[widx]) {
                        seen[widx] = 1;
                        inter[inter_count++] = wins[i];
                    }
                }
            } else {
                unsigned char req[GOMOKU_MAX_CELLS] = {0};
                int kept = 0;
                req[m.row * GOMOKU_MAX_SIZE + m.col] = 1;
                for (i = 0; i < made; ++i) req[wins[i].row * GOMOKU_MAX_SIZE + wins[i].col] = 1;
                for (i = 0; i < inter_count; ++i)
                    if (req[inter[i].row * GOMOKU_MAX_SIZE + inter[i].col])
                        inter[kept++] = inter[i];
                inter_count = kept;
                if (inter_count == 0) goto build_list;
            }
        }
    }
build_list:
    if (!found) return 0;
    memset(added, 0, sizeof(added));
    for (i = 0; i < inter_count; ++i) {
        Move m = inter[i];
        int idx = m.row * GOMOKU_MAX_SIZE + m.col;
        if (added[idx] || !rules_is_legal(position->rules, &position->board, m, side)) continue;
        added[idx] = 1;
        list->candidates[list->count].move = m;
        list->candidates[list->count].priority = position_move_order(position, m, side);
        ++list->count;
    }
    for (row = 0; row < size; ++row) {
        const unsigned short *nb_row = position->neighbors + row * GOMOKU_MAX_SIZE;
        for (col = 0; col < size; ++col) {
            Move m;
            int idx;
            if (!nb_row[col] || position->board.cells[row][col] != STONE_EMPTY) continue;
            idx = row * GOMOKU_MAX_SIZE + col;
            if (added[idx]) continue;
            m.row = row;
            m.col = col;
            if (!(nn_cell_flags(&position->nn, m) & own_f)) continue;
            if (!rules_is_legal(position->rules, &position->board, m, side)) continue;
            added[idx] = 1;
            list->candidates[list->count].move = m;
            list->candidates[list->count].priority = position_move_order(position, m, side);
            ++list->count;
        }
    }
    if (!list->count) return 0;
    if (list->count > 1) sort_candidates(list->candidates, list->count);
    list->truncated = 1;
    search->budget.stats->generated_moves += (uint64_t)list->count;
    return 1;
}

static void generate_and_select_moves(Search *search, Stone side, MoveList *list, int ply,
                                      int depth, int is_pv, int full_candidates)
{
    SearchPosition *position = &search->position;
    const SearchLimits *limits = search->budget.limits;
    Move wins[GOMOKU_MAX_CELLS], blocks[GOMOKU_MAX_CELLS];
    Candidate raw[GOMOKU_MAX_CELLS];
    int raw_count = 0, size = position->board.size;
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
    if (limits->use_modern_search && !full_candidates &&
        try_generate_open_four_defense_moves(search, side, list, ply, is_pv)) {
        return;
    }
    /* Collect nearby empty cells first; defer expensive legality checks until after static ordering. */
    {
        /* 仅在根节点 (ply == 0) 启用 4 格 square3_line4 视野，兼顾远距好手与深层满血吞吐。 */
        int use_wide = (limits->use_modern_search && ply == 0);
        for (row = 0; row < size; ++row) {
            if (budget_check(&search->budget)) return;
            for (col = 0; col < size; ++col) {
                Move move = {row, col};
                if (position->board.cells[row][col] != STONE_EMPTY) continue;
                if (use_wide ? !position_nearby_wide(position, move) : !position_nearby(position, move)) continue;
                raw[raw_count].move = move;
                raw[raw_count].priority = position_move_order(position, move, side);
                ++raw_count;
            }
        }
    }
    sort_candidates(raw, raw_count);
    {
        int cap = full_candidates ? 0 : limits->max_candidates;
        int excluded_root = (!ply && root_excluded_count(search) > 0);
        int saw_any_legal = 0;
        int extra_fours_added = 0;
        int extra_four_limit = (limits->use_modern_search && !is_pv && depth == 1 &&
                                position->board.move_count >= 20) ? 4 : 999;
        if (!full_candidates && limits->use_modern_search && cap > 0) {
            int early = (position->board.move_count <= 14);
            int dense = (position->board.move_count >= 24);
            if (ply == 0 || (ply <= 2 && depth >= 6)) {
                cap += early ? 6 : 4;
            } else if (!is_pv) {
                int c1 = early ? 14 : dense ? 9 : 10;
                int c2 = early ? 16 : dense ? 11 : 12;
                int c3 = early ? 18 : dense ? 13 : 14;
                if (depth == 1 && cap > c1) cap = c1;
                else if (depth == 2 && cap > c2) cap = c2;
                else if (depth == 3 && cap > c3) cap = c3;
            }
        }
        for (i = 0; i < raw_count; ++i) {
            Move move = raw[i].move;
            if (cap && list->count >= cap) {
                int root_hotspot = (!ply && search->root_defense_bonus[move.row][move.col] > 0);
                int blocks_lethal = 0;
                if (!limits->keep_fours && !root_hotspot) {
                    list->truncated = 1;
                    break;
                }
                if (!root_hotspot) {
                    blocks_lethal = limits->use_modern_search && move_blocks_enemy_lethal_fast(position, move, side);
                    if (!blocks_lethal) {
                        if (extra_fours_added >= extra_four_limit ||
                            !move_creates_four_fast(position, move, side, limits->use_modern_search)) {
                            list->truncated = 1;
                            continue;
                        }
                    }
                }
                if (!rules_is_legal(position->rules, &position->board, move, side)) continue;
                saw_any_legal = 1;
                if (excluded_root && root_excluded(search, move)) continue;
                list->candidates[list->count++] = raw[i];
                if (!root_hotspot && !blocks_lethal) ++extra_fours_added;
                ++search->budget.stats->kept_fours;
            } else {
                if (!rules_is_legal(position->rules, &position->board, move, side)) continue;
                saw_any_legal = 1;
                if (excluded_root && root_excluded(search, move)) continue;
                list->candidates[list->count++] = raw[i];
            }
        }
        /* No legal point near the stones: fall back to the first legal point anywhere. */
        if (!saw_any_legal) {
            Move fallback = move_none();
            for (row = 0; fallback.row < 0 && row < size; ++row) {
                if (budget_check(&search->budget)) return;
                for (col = 0; col < size; ++col) {
                    if (position->board.cells[row][col] != STONE_EMPTY) continue;
                    {
                        Move move = {row, col};
                        if (rules_is_legal(position->rules, &position->board, move, side)) {
                            fallback = move;
                            break;
                        }
                    }
                }
            }
            if (fallback.row >= 0) {
                saw_any_legal = 1;
                if (!excluded_root || !root_excluded(search, fallback)) {
                    list->candidates[0].move = fallback;
                    list->candidates[0].priority = position_move_order(position, fallback, side);
                    list->count = 1;
                }
            }
        }
        if (excluded_root && !list->count && saw_any_legal)
            search->root_exhausted = 1;
    }
    search->budget.stats->generated_moves += (uint64_t)list->count;
}

static int root_excluded_count(const Search *search)
{
    int n = search->excluded_count;
    if (search->shared_excluded) {
        int sn = search->shared_excluded->excluded_count;
        if (sn > n) n = sn;
    }
    return n;
}

static int root_excluded(const Search *search, Move move)
{
    int i, n = search->excluded_count;
    for (i = 0; i < n; ++i)
        if (move_equal(search->excluded[i], move)) return 1;
    if (search->shared_excluded) {
        int sn = search->shared_excluded->excluded_count;
        if (sn > AI_MAX_REJECTIONS + AI_MAX_VCT_REJECTIONS)
            sn = AI_MAX_REJECTIONS + AI_MAX_VCT_REJECTIONS;
        for (i = 0; i < sn; ++i)
            if (move_equal(search->shared_excluded->excluded[i], move)) return 1;
    }
    return 0;
}

static void publish_root_excluded(Search *search, Move move, int ref_len)
{
    int idx = search->excluded_count;
    search->excluded[idx] = move;
    search->refutation_length[idx] = ref_len;
    search->excluded_count = idx + 1;
    if (search->shared_excluded && idx < AI_MAX_REJECTIONS + AI_MAX_VCT_REJECTIONS) {
        search->shared_excluded->excluded[idx] = move;
#if TT_USE_C11_ATOMIC
        atomic_thread_fence(memory_order_release);
#endif
        search->shared_excluded->excluded_count = idx + 1;
    }
}

static void score_dynamic_ordering(Search *search, Stone side, MoveList *list, int ply,
                                   Move hash_move, Move prev_move)
{
    const SearchLimits *limits = search->budget.limits;
    int modern = limits->use_modern_search;
    Move cm_move = (modern && prev_move.row >= 0)
        ? search->countermove[side - 1][prev_move.row][prev_move.col]
        : move_none();
    int i;
    if (list->own_wins || list->enemy_wins) {
        for (i = 0; i < list->count; ++i)
            list->candidates[i].priority = position_move_order(&search->position, list->candidates[i].move, side);
        if (!limits->use_ordering) {
            sort_candidates(list->candidates, list->count);
            return;
        }
    }
    if (!limits->use_ordering) return;
    for (i = 0; i < list->count; ++i) {
        Move move = list->candidates[i].move;
        int priority = list->candidates[i].priority + search->history[side - 1][move.row][move.col];
        if (modern && search->position.use_nn && !list->own_wins && !list->enemy_wins) {
            /* 仅对己方合法活四/双冲四加分（不盲目防敌方可能的黑棋四四禁手点）。 */
            if (nn_cell_has_two_four_points(&search->position.nn, move, side)) priority += 2500000;
        }
        if (cm_move.row >= 0 && move_equal(move, cm_move)) priority += 1500000;
        if (move_equal(move, search->killers[ply][1])) priority += 1000000;
        if (move_equal(move, search->killers[ply][0])) priority += 2000000;
        if (move_equal(move, hash_move)) priority += 4000000;
        if (!ply) {
            if (search->root_defense_bonus[move.row][move.col] > 0)
                priority += search->root_defense_bonus[move.row][move.col];
            if (move_equal(move, search->principal_move)) priority += 8000000;
        }
        list->candidates[i].priority = priority;
    }
}

static void pick_next_candidate(MoveList *list, int index)
{
    int best = index, j;
    for (j = index + 1; j < list->count; ++j)
        if (candidate_better(&list->candidates[j], &list->candidates[best])) best = j;
    if (best != index) {
        Candidate tmp = list->candidates[index];
        list->candidates[index] = list->candidates[best];
        list->candidates[best] = tmp;
    }
}

static int terminal_score(GameResult result, Stone side, int ply)
{
    Stone winner = result_winner(result);
    return winner == STONE_EMPTY ? 0 : winner == side ? AI_MATE_SCORE - ply : -AI_MATE_SCORE + ply;
}

/* Fixed-point log2(x) * 16 for x = 0..63, avoiding <math.h> / -lm dependency. */
static const unsigned char ilog2_x16[64] = {
     0,  0, 16, 25, 32, 37, 41, 45, 48, 51, 53, 55, 57, 59, 61, 63,
    64, 65, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, 79,
    80, 81, 81, 82, 83, 83, 84, 85, 85, 86, 86, 87, 87, 88, 88, 89,
    89, 90, 90, 91, 91, 92, 92, 93, 93, 93, 94, 94, 95, 95, 95, 96
};

static int lmr_base(int depth, int move_index)
{
    int d = depth > 63 ? 63 : depth < 1 ? 1 : depth;
    int m = move_index > 63 ? 63 : move_index < 1 ? 1 : move_index;
    /* Approximates floor(0.9 + ln(d)*ln(m)/1.95) for lower EBF at deep plies. */
    return (220 + (int)ilog2_x16[d] * (int)ilog2_x16[m] * 38 / 100) >> 8;
}

static int negamax_impl(Search *search, Stone side, int depth, int alpha, int beta,
                        int ply, int extensions, int allow_null, int cut_node,
                        Move prev_move, Move skip_move, Move *best_move)
{
    MoveList list;
    Move hash_move = move_none();
    Move tried[GOMOKU_MAX_CELLS];
    int tried_count = 0;
    SearchPosition *position = &search->position;
    const SearchLimits *limits = search->budget.limits;
    SearchResult *stats = search->budget.stats;
    TTEntry entry;
    uint64_t key = position_key(position, side);
    int i, score, original_alpha = alpha, best = -AI_MATE_SCORE;
    int modern = limits->use_modern_search;
    int is_pv = (beta - alpha) > 1;
    int root_has_excluded = (!ply && root_excluded_count(search) > 0);
    int has_skip = (skip_move.row >= 0);
    int use_tt = (!root_has_excluded && !has_skip);
    int has_static_eval = 0, static_eval = 0, improving = 0;
    int tt_hit = 0, tt_val = 0;
    if (!budget_enter(&search->budget)) return 0;
    if (ply > stats->seldepth) stats->seldepth = ply;
    if (ply >= AI_MAX_PLY - 1) return position_evaluate(position, side);
    search->eval_stack[ply] = AI_MATE_SCORE;
    if (use_tt && search->table && search->table->count) ++stats->tt_probes;
    if (use_tt && search->table && tt_probe(search->table, key, &entry)) {
        ++stats->tt_hits;
        tt_hit = 1;
        tt_val = tt_score(&entry, ply);
        if (rules_is_legal(position->rules, &position->board, entry.move, side) &&
            (!root_has_excluded || !root_excluded(search, entry.move)))
            hash_move = entry.move;
        {
            int depth_ok = modern ? (entry.depth >= depth)
                                  : (entry.depth == depth && entry.extensions == extensions);
            int cutoff_ok = !modern || !is_pv || (ply > 0 && entry.bound == TT_EXACT);
            if (depth_ok && cutoff_ok && (hash_move.row >= 0 || depth <= 0)) {
                score = tt_val;
                /* PV 节点禁止直接信任 TT 中的 Mate 分数截断，杜绝持久化 TT 假杀毒化。 */
                if (!(modern && is_pv && (score > AI_MATE_SCORE / 2 || score < -AI_MATE_SCORE / 2)) &&
                    (entry.bound == TT_EXACT || (entry.bound == TT_LOWER && score >= beta) ||
                     (entry.bound == TT_UPPER && score <= alpha))) {
                    if (hash_move.row >= 0) *best_move = hash_move;
                    ++stats->tt_cutoffs;
                    return score;
                }
            }
        }
    }
    /* Fast leaf path: avoid full-board move generation and legality checks when
     * depth <= 0 and no forced defence extension is triggered. */
    if (depth <= 0) {
        Move wins[GOMOKU_MAX_CELLS], blocks[GOMOKU_MAX_CELLS];
        int own_wins = position_wins(position, side, wins);
        int enemy_wins = position_wins(position, stone_other(side), blocks);
        if (budget_check(&search->budget)) return 0;
        if (own_wins) {
            int first_legal = -1;
            for (i = 0; i < own_wins; ++i)
                if (rules_is_legal(position->rules, &position->board, wins[i], side)) { first_legal = i; break; }
            if (first_legal >= 0) {
                *best_move = wins[first_legal];
                best = AI_MATE_SCORE - ply - 1;
                goto exact;
            }
        }
        if (enemy_wins) {
            list.count = 0;
            list.own_wins = 0;
            list.enemy_wins = enemy_wins;
            list.truncated = 0;
            for (i = 0; i < enemy_wins; ++i)
                if (rules_is_legal(position->rules, &position->board, blocks[i], side))
                    list.candidates[list.count++].move = blocks[i];
            if (enemy_wins > 1 || !list.count) {
                if (list.count) *best_move = list.candidates[0].move;
                best = -AI_MATE_SCORE + ply + 2;
                goto exact;
            }
            if (extensions == 0) {
                best = position_evaluate(position, side);
                goto exact;
            }
            goto search_moves;
        }
        if (modern && position->use_nn) {
            Move tac_move = move_none();
            int tac_len = 0;
            if (leaf_tactical_win(position, side, &search->budget, is_pv, ply, &tac_move, &tac_len)) {
                if (ply + tac_len > stats->seldepth) stats->seldepth = ply + tac_len;
                *best_move = tac_move;
                best = AI_MATE_SCORE - ply - tac_len;
                goto exact;
            }
            if (search->budget.aborted) return 0;
        }
        if (!has_any_legal_move(search, side)) {
            if (search->budget.aborted) return 0;
            best = terminal_score(rules_no_moves_result(position->rules, &position->board, side), side, ply);
            goto exact;
        }
        if (search->budget.aborted) return 0;
        best = position_evaluate(position, side);
        goto exact;
    }
    /* Pre-move-generation modern pruning (non-PV, no immediate win/loss threats, not in SE probe). */
    if (modern && !is_pv && !has_skip && position->use_nn &&
        beta < AI_MATE_SCORE / 2 && beta > -AI_MATE_SCORE / 2 &&
        (!position->cache_wins || (!position->win_count[0] && !position->win_count[1]))) {
        Move tmp[GOMOKU_MAX_CELLS];
        if (!position_wins(position, side, tmp) && !position_wins(position, stone_other(side), tmp)) {
            int checked_enemy_threat = 0, enemy_threat = 0;
            static_eval = position_evaluate(position, side);
            has_static_eval = 1;
            search->eval_stack[ply] = static_eval;
            improving = (ply >= 2 && search->eval_stack[ply - 2] != AI_MATE_SCORE &&
                         static_eval > search->eval_stack[ply - 2]);
            /* Reverse Futility Pruning calibrated to mix128-p4-best eval scale (std ~3100). */
            if (depth <= 3) {
                int rfp_margin = depth == 1 ? 780 : depth == 2 ? 1350 : 1950;
                if (improving) rfp_margin -= 120;
                if (static_eval - rfp_margin >= beta) {
                    enemy_threat = enemy_has_open_four_threat(position, stone_other(side));
                    checked_enemy_threat = 1;
                    if (!enemy_threat) return static_eval - rfp_margin;
                }
            }
            /* Dynamic Null Move Pruning: skip when opponent holds an open-four / double-four threat. */
            if (allow_null && depth >= 3 && position->board.move_count >= 6 && static_eval >= beta + 160) {
                if (!checked_enemy_threat) {
                    enemy_threat = enemy_has_open_four_threat(position, stone_other(side));
                    checked_enemy_threat = 1;
                }
                if (!enemy_threat) {
                    Move null_best = move_none();
                    int diff = static_eval - beta;
                    int null_r = 3 + depth / 4 + (diff > 1200 ? 2 : diff > 600 ? 1 : 0);
                    int null_depth = depth - null_r;
                    int null_score;
                    if (null_depth < 0) null_depth = 0;
                    null_score = -negamax_impl(search, stone_other(side), null_depth,
                                               -beta, -beta + 1, ply + 1, extensions, 0, !cut_node,
                                               move_none(), move_none(), &null_best);
                    if (search->budget.aborted) return 0;
                    if (null_score >= beta && null_score < AI_MATE_SCORE / 2) return beta;
                }
            }
            /* Calibrated ProbCut (non-PV, depth >= 5): verify hash_move at depth - 4 against a raised
             * beta margin (calibrated to mix128-p4 eval std ~3100) to slash deep-tree EBF. */
            if (depth >= 5 && hash_move.row >= 0 && (!checked_enemy_threat || !enemy_threat)) {
                int prob_beta = beta + 1850 + 220 * (depth - 5);
                int prob_depth = depth - 4;
                if (prob_beta < AI_MATE_SCORE / 2 &&
                    (static_eval >= beta - 400 || (tt_hit && tt_val >= prob_beta)) &&
                    !(tt_hit && entry.depth >= prob_depth && entry.bound == TT_UPPER && tt_val < prob_beta)) {
                    if (!checked_enemy_threat) {
                        enemy_threat = enemy_has_open_four_threat(position, stone_other(side));
                        checked_enemy_threat = 1;
                    }
                    if (!enemy_threat) {
                        PositionUndo pc_undo;
                        Move pc_child_best = move_none();
                        GameResult pc_res;
                        int pc_score;
                        position_make(position, hash_move, side, &pc_undo);
                        if (search->table) tt_prefetch(search->table, position_key(position, stone_other(side)));
                        pc_res = rules_after_move(position->rules, &position->board, hash_move);
                        pc_score = pc_res != GAME_ONGOING ? terminal_score(pc_res, side, ply + 1) :
                            -negamax_impl(search, stone_other(side), prob_depth, -prob_beta, -prob_beta + 1,
                                          ply + 1, extensions, 1, !cut_node, hash_move, move_none(), &pc_child_best);
                        position_unmake(position, &pc_undo);
                        if (search->budget.aborted) return 0;
                        if (pc_score >= prob_beta && pc_score < 11000) {
                            if (search->table && use_tt)
                                tt_store(search->table, key, prob_depth + 1, extensions, ply, pc_score, TT_LOWER, hash_move);
                            return pc_score;
                        }
                    }
                }
            }
        }
    }
    /* Internal Iterative Reductions (IIR): reduce depth by 1 on deep nodes without a hash move. */
    if (modern && !has_skip && depth >= 5 && hash_move.row < 0 && ply > 0) --depth;

    /* Staged Move Generation + Singular Extension / Multi-Cut:
     * 当存在合法 hash_move 且无立即胜负点时，优先试搜 hash_move（并在深节点检测其奇异性）；
     * 若直接触发 Beta 截断（约 70-85% Cut-Node），则完全跳过昂贵的 45 次 nn_policy 与排序！ */
    {
        int tried_hash = 0;
        if (modern && limits->use_ordering && !has_skip && ply > 0 && depth >= 1 && hash_move.row >= 0 &&
            position->cache_wins && !position->win_count[0] && !position->win_count[1]) {
            PositionUndo h_undo;
            Move h_child_best = move_none();
            GameResult h_res;
            int hash_ext = 0;
            /* Singular Extension & Multi-Cut (depth >= 8): margin calibrated to eval std ~3100
             * so only genuinely unique moves (by >= 120*depth) extend, while redundant cut moves multi-cut. */
            if (depth >= 8 && extensions > 4 && tt_hit && entry.depth >= depth - 3 &&
                (entry.bound == TT_LOWER || entry.bound == TT_EXACT) &&
                tt_val < 11000 && tt_val > -11000) {
                int se_beta = tt_val - 120 * depth;
                int se_depth = (depth - 1) / 2;
                Move se_best = move_none();
                int se_score = negamax_impl(search, side, se_depth, se_beta - 1, se_beta,
                                            ply, extensions - 1, 0, cut_node, prev_move, hash_move, &se_best);
                if (search->budget.aborted) return 0;
                if (se_score < se_beta) {
                    hash_ext = 1;
                } else if (!is_pv && se_beta >= beta && se_score >= se_beta) {
                    return se_beta;
                }
            }
            position_make(position, hash_move, side, &h_undo);
            if (search->table) tt_prefetch(search->table, position_key(position, stone_other(side)));
            h_res = rules_after_move(position->rules, &position->board, hash_move);
            score = h_res != GAME_ONGOING ? terminal_score(h_res, side, ply + 1) :
                -negamax_impl(search, stone_other(side), depth - 1 + hash_ext, -beta, -alpha,
                              ply + 1, extensions - hash_ext, 1, is_pv ? 0 : !cut_node, hash_move, move_none(), &h_child_best);
            position_unmake(position, &h_undo);
            if (search->budget.aborted) return 0;
            tried_hash = 1;
            best = score;
            *best_move = hash_move;
            if (score > alpha) alpha = score;
            if (alpha >= beta) {
                int bonus = depth * depth;
                int *history = &search->history[side - 1][hash_move.row][hash_move.col];
                ++stats->beta_cutoffs;
                *history += bonus;
                if (*history > 100000) *history /= 2;
                if (prev_move.row >= 0)
                    search->countermove[side - 1][prev_move.row][prev_move.col] = hash_move;
                if (!move_equal(search->killers[ply][0], hash_move)) {
                    search->killers[ply][1] = search->killers[ply][0];
                    search->killers[ply][0] = hash_move;
                }
                if (search->table && use_tt)
                    tt_store(search->table, key, depth, extensions, ply, best, TT_LOWER, hash_move);
                return best;
            }
            tried[tried_count++] = hash_move;
        }

        generate_and_select_moves(search, side, &list, ply, depth, is_pv, 0);
        if (search->budget.aborted) return 0;
        if (!ply && search->root_exhausted) return -AI_MATE_SCORE;
        if (!ply && root_excluded_count(search) > 0 && !list.own_wins && list.enemy_wins) {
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
            if (tried_hash) goto store_and_return;
            best = terminal_score(rules_no_moves_result(position->rules, &position->board, side), side, ply);
            goto exact;
        }
        if (modern && !is_pv && position->use_nn && !has_static_eval && depth <= 4 && !list.enemy_wins) {
            static_eval = position_evaluate(position, side);
            has_static_eval = 1;
            search->eval_stack[ply] = static_eval;
            improving = (ply >= 2 && search->eval_stack[ply - 2] != AI_MATE_SCORE &&
                         static_eval > search->eval_stack[ply - 2]);
        }
        goto search_moves_with_hash;

search_moves:
        tried_hash = 0;
search_moves_with_hash:
        score_dynamic_ordering(search, side, &list, ply, hash_move, prev_move);
        {
            /* 节制深层非 PV 节点的单防延伸配额，防止中后盘大量闲冲四零深度消耗排列爆炸；
             * PV 节点与近根 (ply <= 6) 保持满额 15 层延伸。 */
            int single_reply_ext = (modern && depth > 0 && list.enemy_wins == 1 && list.count == 1 &&
                                    extensions > 0 && (is_pv || ply <= 6 || extensions > 7)) ? 1 : 0;
            int child_depth = depth > 0 ? (depth - 1 + single_reply_ext) : (depth - 1);
            int child_ext = extensions - (depth <= 0 ? 1 : single_reply_ext);
            int lmp_limit = depth == 1 ? 6 : depth == 2 ? 10 : depth == 3 ? 14 : depth == 4 ? 18 : 999;
            int fut_margin = depth == 1 ? 650 : depth == 2 ? 1150 : 1700;
            int searched = tried_hash;
            int initial_best = best;
            Move initial_best_move = *best_move;
            int pass_allow_prune = 1;
            int full_expanded = 0;
            unsigned char already_searched[GOMOKU_MAX_CELLS];
            if (modern && has_static_eval && !improving && depth >= 2 && depth <= 4 && lmp_limit > 6)
                lmp_limit -= 2;
            memset(already_searched, 0, sizeof(already_searched));
            if (tried_hash) already_searched[hash_move.row * GOMOKU_MAX_SIZE + hash_move.col] = 1;
            for (;;) {
                int pruned_this_pass = 0;
                for (i = 0; i < list.count; ++i) {
                    Move move, child_best = move_none();
                    PositionUndo undo;
                    GameResult result;
                    int cell_idx;
                    if ((pass_allow_prune || full_expanded) && limits->use_ordering) pick_next_candidate(&list, i);
                    move = list.candidates[i].move;
                    cell_idx = move.row * GOMOKU_MAX_SIZE + move.col;
                    if (has_skip && move_equal(move, skip_move)) continue;
                    if (full_expanded) {
                        if (already_searched[cell_idx]) continue;
                    } else if (tried_hash && move_equal(move, hash_move)) {
                        continue;
                    }
                    if (budget_check(&search->budget)) return 0;
                    if (!modern) {
                        position_make(position, move, side, &undo);
                        if (search->table) tt_prefetch(search->table, position_key(position, stone_other(side)));
                        result = rules_after_move(position->rules, &position->board, move);
                        score = result != GAME_ONGOING ? terminal_score(result, side, ply + 1) :
                            -negamax_impl(search, stone_other(side), depth - 1, -beta, -alpha,
                                          ply + 1, extensions - (depth <= 0), 1, 0, move, move_none(), &child_best);
                        position_unmake(position, &undo);
                    } else {
                        int is_special = (searched == 0 || list.enemy_wins || single_reply_ext ||
                                          move_equal(move, hash_move) ||
                                          move_equal(move, search->killers[ply][0]) ||
                                          move_equal(move, search->killers[ply][1]));
                        int is_four = (position->use_nn && !list.enemy_wins)
                            ? move_creates_four_fast(position, move, side, 1) : 0;
                        int blocks_lethal = (!is_special && position->use_nn && !list.enemy_wins)
                            ? move_blocks_enemy_lethal_fast(position, move, side) : 0;
                        int is_open_three = (!is_special && !is_four && !blocks_lethal && position->use_nn && !list.enemy_wins)
                            ? move_creates_open_three_fast(position, move, side) : 0;
                        int is_threat = (is_special || is_four || blocks_lethal || is_open_three);
                        int move_ext = 0;
                        int move_child_depth = child_depth;
                        int move_child_ext = child_ext;
                        int reduction = 0;
                        /* 冲四进攻延伸：仅对 PV 或首着冲四启用，防非 PV 组合爆炸同时保住连冲深度。 */
                        if (is_four && depth > 0 && !single_reply_ext && child_ext > 0 && ply < 28 &&
                            (is_pv || searched == 0)) {
                            move_ext = 1;
                            move_child_depth = child_depth + 1;
                            move_child_ext = child_ext - 1;
                        }
                        /* 校准后的 LMP (depth 1..4) & Futility Pruning (depth 1..3)。 */
                        if (pass_allow_prune && !is_pv && !is_threat && depth >= 1 && depth <= 4 && best > -AI_MATE_SCORE / 2) {
                            if (searched >= lmp_limit) { pruned_this_pass = 1; continue; }
                            if (depth <= 3 && has_static_eval && alpha < AI_MATE_SCORE / 2 && alpha > -AI_MATE_SCORE / 2 &&
                                static_eval + fut_margin <= alpha) { pruned_this_pass = 1; continue; }
                        }
                        if (depth >= 3 && !full_expanded && !move_ext && !is_special && !blocks_lethal) {
                            if (!is_four && !is_open_three && searched >= (2 + (search->worker_id & 1))) {
                                int hist = search->history[side - 1][move.row][move.col];
                                reduction = lmr_base(depth, searched + 1);
                                if (is_pv && reduction > 0) --reduction;
                                if (!is_pv && cut_node && searched >= 3) ++reduction;
                                if (!is_pv && has_static_eval && !improving && searched >= 4) ++reduction;
                                if (hist > 2500 && reduction > 0) --reduction;
                                else if (hist < -2500) ++reduction;
                            } else if (!is_pv && is_open_three && searched >= 3) {
                                /* 中后盘靠后序位纯活三允许温和 LMR（高优活三前 3 着全深），遏制密集盘面 EBF 爆炸。 */
                                reduction = lmr_base(depth, searched + 1) - 1;
                                if (cut_node && searched >= 6) ++reduction;
                                if (reduction < 1) reduction = 1;
                                if (reduction > 3) reduction = 3;
                            } else if (!is_pv && is_four && searched >= 4) {
                                /* 非 PV 靠后闲冲四施加 1~2 层轻度 LMR，若能打穿 alpha 自动全深重搜不漏杀。 */
                                reduction = (searched >= 8 && depth >= 5) ? 2 : 1;
                            }
                            if (move_child_depth - reduction < 1) reduction = move_child_depth - 1;
                            if (reduction < 0) reduction = 0;
                        }
                        position_make(position, move, side, &undo);
                        if (search->table) tt_prefetch(search->table, position_key(position, stone_other(side)));
                        result = rules_after_move(position->rules, &position->board, move);
                        if (result != GAME_ONGOING) {
                            score = terminal_score(result, side, ply + 1);
                        } else if (searched == 0) {
                            score = -negamax_impl(search, stone_other(side), move_child_depth, -beta, -alpha,
                                                  ply + 1, move_child_ext, 1, is_pv ? 0 : !cut_node, move, move_none(), &child_best);
                        } else {
                            score = -negamax_impl(search, stone_other(side), move_child_depth - reduction, -alpha - 1, -alpha,
                                                  ply + 1, move_child_ext, 1, 1, move, move_none(), &child_best);
                            if (!search->budget.aborted && reduction > 0 && score > alpha) {
                                score = -negamax_impl(search, stone_other(side), move_child_depth, -alpha - 1, -alpha,
                                                      ply + 1, move_child_ext, 1, !cut_node, move, move_none(), &child_best);
                            }
                            if (!search->budget.aborted && score > alpha && score < beta) {
                                score = -negamax_impl(search, stone_other(side), move_child_depth, -beta, -alpha,
                                                      ply + 1, move_child_ext, 1, 0, move, move_none(), &child_best);
                            }
                        }
                        position_unmake(position, &undo);
                    }
                    already_searched[cell_idx] = 1;
                    ++searched;
                    if (search->budget.aborted) return 0;
                    if (score > best) { best = score; *best_move = move; }
                    if (score > alpha) alpha = score;
                    if (alpha >= beta) {
                        int bonus = depth > 0 ? depth * depth : 1;
                        int *history = &search->history[side - 1][move.row][move.col];
                        ++stats->beta_cutoffs;
                        *history += bonus;
                        if (*history > 100000) *history /= 2;
                        if (modern) {
                            int malus = bonus / 2;
                            int k;
                            for (k = 0; k < tried_count; ++k) {
                                int *h = &search->history[side - 1][tried[k].row][tried[k].col];
                                *h -= malus;
                                if (*h < -50000) *h = -50000;
                            }
                            if (prev_move.row >= 0)
                                search->countermove[side - 1][prev_move.row][prev_move.col] = move;
                        }
                        if (!move_equal(search->killers[ply][0], move)) {
                            search->killers[ply][1] = search->killers[ply][0];
                            search->killers[ply][0] = move;
                        }
                        break;
                    }
                    if (modern && tried_count < GOMOKU_MAX_CELLS) tried[tried_count++] = move;
                }
                /* 若因 LMP/Futility 跳过了候选而误判必败，立即关闭前向剪枝重搜一遍。 */
                if (modern && pass_allow_prune && pruned_this_pass && best < -AI_MATE_SCORE / 2 && alpha < beta) {
                    pass_allow_prune = 0;
                    best = initial_best;
                    *best_move = initial_best_move;
                    alpha = original_alpha;
                    if (best > alpha) alpha = best;
                    searched = tried_hash;
                    tried_count = tried_hash ? 1 : 0;
                    memset(already_searched, 0, sizeof(already_searched));
                    if (tried_hash) already_searched[hash_move.row * GOMOKU_MAX_SIZE + hash_move.col] = 1;
                    continue;
                }
                /* PV 线 (ply <= 28) 或近根 (ply <= 4 && depth <= 4) 因 cap 截断算出必败时按需补搜剩余合法防点，
                 * 彻底杜绝 3s 深层截断负杀倒灌为 +2398x 幻觉分误导 PV，同时保持非 PV 零补搜开销！ */
                if (modern && !has_skip && !full_expanded && list.truncated && best < -AI_MATE_SCORE / 2 && alpha < beta &&
                    !list.own_wins && !list.enemy_wins && depth > 0 &&
                    ((is_pv && ply <= 28) || (depth <= 4 && ply <= 4))) {
                    full_expanded = 1;
                    pass_allow_prune = 0;
                    generate_and_select_moves(search, side, &list, ply, depth, is_pv, 1);
                    if (search->budget.aborted) return 0;
                    score_dynamic_ordering(search, side, &list, ply, hash_move, prev_move);
                    continue;
                }
                break;
            }
            if (modern && !full_expanded && list.truncated && best < -AI_MATE_SCORE / 2) {
                /* 深层被 cap 截断的疑似负杀：钳位为带 ply 梯度的重度劣势分并仅存 TT_UPPER，
                 * 避免高于正常估值范围过多的 +2397x 假优诱饵，同时保留抵抗距离区分度与零补搜开销。 */
                best = -12000 + ply;
                if (search->table && use_tt)
                    tt_store(search->table, key, depth, extensions, ply, best, TT_UPPER, *best_move);
                return best;
            }
        }
    }
store_and_return:
    if (search->table && use_tt)
        tt_store(search->table, key, depth, extensions, ply, best,
                 best <= original_alpha ? TT_UPPER : best >= beta ? TT_LOWER : TT_EXACT, *best_move);
    return best;
exact:
    if (search->table && use_tt)
        tt_store(search->table, key, depth, extensions, ply, best, TT_EXACT, *best_move);
    return best;
}

static int negamax(Search *search, Stone side, int depth, int alpha, int beta,
                   int ply, int extensions, Move *best_move)
{
    return negamax_impl(search, side, depth, alpha, beta, ply, extensions, 1, 0, move_none(), move_none(), best_move);
}

static int valid_limits(const SearchLimits *limits)
{
    return limits && limits->max_depth >= 1 && limits->max_depth <= AI_MAX_DEPTH &&
        limits->max_candidates >= 0 && limits->max_candidates <= GOMOKU_MAX_CELLS &&
        (!limits->time_limit_ms || limits->now_ms) && limits->tt_mb >= 0 && limits->tt_mb <= 1024 &&
        (limits->use_ordering == 0 || limits->use_ordering == 1) &&
        (limits->use_incremental == 0 || limits->use_incremental == 1) &&
        limits->vcf_depth >= 0 && limits->vcf_depth <= AI_MAX_VCF_DEPTH &&
        (limits->use_fast_threats == 0 || limits->use_fast_threats == 1) &&
        (limits->use_window_ordering == 0 || limits->use_window_ordering == 1) &&
        (limits->keep_fours == 0 || limits->keep_fours == 1) &&
        (limits->verify_wins == 0 || limits->verify_wins == 1) &&
        (limits->use_nn == 0 || limits->use_nn == 1) &&
        limits->vct_depth >= 0 && limits->vct_depth <= AI_MAX_VCF_DEPTH &&
        (limits->use_modern_search == 0 || limits->use_modern_search == 1) &&
        limits->threads >= 0 && limits->threads <= AI_MAX_THREADS;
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

/* Run a budgeted DF-PN defence check after `move`; returns VCF_WIN/VCF_NOT_FOUND/VCF_UNKNOWN. */
static VcfStatus loses_to_vct_budgeted(Search *search, Stone side, Move move,
                                       int vct_depth, uint64_t node_cap, uint64_t time_cap,
                                       int *length, VcfResult *out_proof)
{
    SearchPosition *position = &search->position;
    PositionUndo undo;
    VcfResult proof;
    VcfStatus status = VCF_UNKNOWN;
    if (!node_cap || (search->budget.limits->time_limit_ms && !time_cap)) return VCF_UNKNOWN;
    position_make_vct(position, move, side, &undo);
    if (rules_after_move(position->rules, &position->board, move) == GAME_ONGOING) {
        vct_search(position, stone_other(side), &search->budget, vct_depth,
                   node_cap, time_cap, &proof);
        search->budget.stats->vct_nodes += proof.nodes;
        status = proof.status;
        if (proof.status == VCF_WIN) {
            *length = proof.length;
            if (out_proof) *out_proof = proof;
        }
    } else {
        status = VCF_NOT_FOUND;
    }
    position_unmake_vct(position, &undo);
    return status;
}

/* Feed opponent's winning VCT attacker hotspots back into root ordering so the
 * next re-search prioritizes counter-occupying the threat nexus. */
static void record_vct_defense_hotspots(Search *search, const VcfResult *proof)
{
    static const int bonuses[4] = {3000000, 1800000, 1000000, 600000};
    int k;
    for (k = 0; k < 4; ++k) {
        int idx = 2 * k;
        Move m;
        if (idx >= proof->length) break;
        m = proof->line[idx];
        if (m.row >= 0 && m.row < search->position.board.size &&
            m.col >= 0 && m.col < search->position.board.size &&
            search->position.board.cells[m.row][m.col] == STONE_EMPTY) {
            if (bonuses[k] > search->root_defense_bonus[m.row][m.col])
                search->root_defense_bonus[m.row][m.col] = bonuses[k];
        }
    }
}

/* Does the opponent have a forcing win (fours and open threes) after side
 * plays move? Anything short of a found win accepts the move. */
static int loses_to_vct(Search *search, Stone side, Move move, int *length)
{
    uint64_t time_cap, cap = vct_allowance(search, &time_cap);
    return loses_to_vct_budgeted(search, side, move, search->budget.limits->vct_depth, cap, time_cap, length, NULL) == VCF_WIN;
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
    position_make_vct(position, move, side, &undo);
    if (rules_after_move(position->rules, &position->board, move) == GAME_ONGOING) {
        vcf_search(position, stone_other(side), &search->budget, AI_VERIFY_VCF_DEPTH,
                   AI_VERIFY_VCF_NODES, time_cap, &proof);
        search->budget.stats->vcf_nodes += proof.nodes;
        if (proof.status == VCF_WIN) {
            refuted = 1;
            *length = proof.length;
        }
    }
    position_unmake_vct(position, &undo);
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

typedef struct {
    Search *sp;
    SearchResult stats;
    Stone side;
    int root_ext;
    int max_depth;
    int run_deep_vct;
    int root_eval;
    VctTable *vct_table;
    volatile int *shared_stop;
    int vct_win;
    VcfResult vct_proof;
    int mate_win;
    Move mate_move;
    int mate_score;
    int mate_depth;
    Move best_move;
    int best_score;
    int best_depth;
} SmpWorker;

static void smp_worker_run(SmpWorker *w)
{
    Search *sp = w->sp;
    int depth;
    if (w->run_deep_vct && !(*w->shared_stop)) {
        VcfResult proof;
        int length = 0;
        uint64_t tlim = sp->budget.limits->time_limit_ms;
        int vct_d = 18;
        uint64_t vct_n = 1500000u;
        uint64_t vct_t = 280u;
        /* 自适应算杀预算：1s 快棋保持 18层/1.5M/<=280ms；
         * 3s+ 实战避免无效进攻长耗饿死主搜索：优势局 20层/2.2M/<=600ms，
         * 均势/劣势局 18层/1.0M/<=250ms，中后期守势 16层/300k/<=80ms，
         * 尽快汇入多核主搜索释放全部 4 核深度。 */
        if (tlim >= 2500u) {
            if (sp->position.board.move_count >= 24 && w->root_eval < -300) {
                vct_d = 16;
                vct_n = 300000u;
                vct_t = 80u;
            } else if (w->root_eval >= 400) {
                vct_d = 20;
                vct_n = 2200000u;
                vct_t = 600u;
            } else {
                vct_d = 18;
                vct_n = 1000000u;
                vct_t = 250u;
            }
        } else if (tlim > 1200u) {
            vct_d = 18;
            vct_n = 1600000u;
            vct_t = 400u;
            if (sp->position.board.move_count >= 24 && w->root_eval < -300) {
                vct_n = 300000u;
                vct_t = 80u;
            }
        } else if (tlim > 0u) {
            uint64_t scaled = tlim * 28u / 100u;
            if (scaled < vct_t) vct_t = scaled;
            if (vct_t < 40u) vct_t = 40u;
            if (sp->position.board.move_count >= 24 && w->root_eval < -300) {
                vct_t = vct_t / 3u;
                vct_n = vct_n / 3u;
                if (vct_t < 40u) vct_t = 40u;
                if (vct_n < 300000u) vct_n = 300000u;
            }
        }
        vct_search_with_table(&sp->position, w->side, &sp->budget, vct_d, vct_n, vct_t, w->vct_table, &proof);
        w->stats.vct_nodes += proof.nodes;
        if (proof.status == VCF_WIN && !(*w->shared_stop) && !sp->budget.aborted &&
            !refuted_by_vcf(sp, w->side, proof.line[0], &length) && !sp->budget.aborted) {
            w->vct_proof = proof;
            w->vct_win = 1;
            *w->shared_stop = 1;
            return;
        }
        if (*w->shared_stop || sp->budget.aborted) return;
    }
    /* B3: 多核 Lazy SMP 起始深度与 Aspiration 宽度差异化错峰（覆盖 4~8 核）。 */
    depth = 1 + (sp->worker_id % 3);
    {
        int prev_score = 0;
        int seen_excl = 0;
        while (depth <= w->max_depth && !(*w->shared_stop)) {
            Move best;
            int score;
            int cur_excl = root_excluded_count(sp);
            if (cur_excl != seen_excl) {
                seen_excl = cur_excl;
                if (sp->principal_move.row >= 0 && root_excluded(sp, sp->principal_move)) {
                    sp->principal_move = move_none();
                    prev_score = 0;
                    if (depth > 5) depth = 5;
                }
            }
            best = sp->principal_move;
            if (depth < 4 || prev_score >= AI_MATE_SCORE / 2 || prev_score <= -AI_MATE_SCORE / 2) {
                score = negamax(sp, w->side, depth, -AI_MATE_SCORE, AI_MATE_SCORE, 0, w->root_ext, &best);
            } else {
                int delta = sp->position.use_nn ? (240 + (sp->worker_id & 3) * 60) : 800;
                int alpha = prev_score - delta < -AI_MATE_SCORE ? -AI_MATE_SCORE : prev_score - delta;
                int beta = prev_score + delta > AI_MATE_SCORE ? AI_MATE_SCORE : prev_score + delta;
                for (;;) {
                    score = negamax(sp, w->side, depth, alpha, beta, 0, w->root_ext, &best);
                    if (sp->budget.aborted || *w->shared_stop) break;
                    if (score <= alpha) {
                        alpha = delta > 6000 ? -AI_MATE_SCORE : (alpha - delta < -AI_MATE_SCORE ? -AI_MATE_SCORE : alpha - delta);
                        delta *= 2;
                    } else if (score >= beta) {
                        beta = delta > 6000 ? AI_MATE_SCORE : (beta + delta > AI_MATE_SCORE ? AI_MATE_SCORE : beta + delta);
                        delta *= 2;
                    } else {
                        break;
                    }
                }
            }
            if (sp->budget.aborted || *w->shared_stop) break;
            if (best.row >= 0 && !root_excluded(sp, best)) {
                sp->principal_move = best;
                w->best_move = best;
                w->best_score = score;
                w->best_depth = depth;
            }
            prev_score = score;
            /* Worker 仅对 1~2 步铁杀立即拉闸停搜，远距选择性 Mate 交由主线程继续验证。 */
            if (score >= AI_MATE_SCORE - 3 && best.row >= 0) {
                int ref_len = 0;
                if (!sp->budget.limits->verify_wins || !refuted_by_vcf(sp, w->side, best, &ref_len)) {
                    if (!sp->budget.aborted && !(*w->shared_stop)) {
                        w->mate_win = 1;
                        w->mate_move = best;
                        w->mate_score = score;
                        w->mate_depth = depth;
                        *w->shared_stop = 1;
                        return;
                    }
                }
            }
            depth += 1 + (((sp->worker_id + depth) % 3) == 0 ? 1 : 0);
        }
    }
}

#ifdef _WIN32
static DWORD WINAPI smp_thread_entry(LPVOID arg)
{
    smp_worker_run((SmpWorker *)arg);
    return 0;
}
#else
static void *smp_thread_entry(void *arg)
{
    smp_worker_run((SmpWorker *)arg);
    return NULL;
}
#endif

int ai_load_opening_book(const char *path)
{
    return external_book_load(path);
}

int ai_opening_book_entries(void)
{
    return external_book_size();
}

AIStatus ai_choose_move(const Board *board, Stone side, const RuleSet *rules,
                        const SearchLimits *limits, const EvaluationWeights *weights,
                        SearchResult *result)
{
    Search *sp;
    TranspositionTable local_table;
    EvaluationWeights defaults = evaluation_default_weights();
    const EvaluationWeights *active_weights = weights ? weights : &defaults;
    int row, col, depth, own_stones = 0, fallback_priority = -AI_MATE_SCORE;
    int use_persistent_tt, root_ext, prev_score = 0, modern_vct = 0, vct_defense_exhausted = 0;
    int num_threads, num_workers = 0, w;
    volatile int shared_stop = 0;
    SmpSharedExcluded shared_excluded;
    SmpWorker workers[AI_MAX_THREADS];
#ifdef _WIN32
    HANDLE thread_handles[AI_MAX_THREADS];
#else
    pthread_t thread_handles[AI_MAX_THREADS];
    int thread_started[AI_MAX_THREADS];
#endif
    if (!result) return AI_INVALID_ARGUMENT;
    memset(result, 0, sizeof(*result));
    result->move = move_none();
    result->vcf_status = VCF_DISABLED;
    if (!board || board->size < GOMOKU_MIN_SIZE || board->size > GOMOKU_MAX_SIZE ||
        stone_other(side) == STONE_EMPTY || !rules_valid(rules) || !valid_limits(limits)) return AI_INVALID_ARGUMENT;
    if (rules_position_result(rules, board) != GAME_ONGOING) return AI_NO_MOVE;
    sp = (Search *)calloc(1, sizeof(*sp));
    if (!sp) return AI_NO_MOVE;
    memset(&local_table, 0, sizeof(local_table));
    memset(&shared_excluded, 0, sizeof(shared_excluded));
    memset(workers, 0, sizeof(workers));
    sp->shared_excluded = &shared_excluded;
    sp->budget.limits = limits;
    sp->budget.stats = result;
    sp->principal_move = move_none();
    sp->safe_move = move_none();
    init_search_heuristics(sp);
    if (limits->now_ms) sp->budget.started = limits->now_ms(limits->clock_context);
    /* Optional external D4-symmetric Renju opening book (.gbook) for timed modern course play (<0.1ms). */
    if (limits->use_modern_search && limits->time_limit_ms > 0) {
        Move book_move;
        if (external_book_lookup(board, side, rules, &book_move)) {
            result->move = book_move;
            result->completed_depth = 1;
            sp->budget.stop = AI_STOP_TACTIC;
            use_persistent_tt = 0;
            goto done;
        }
    }
    /* Establish a legal answer before interruptible work. */
    for (row = 0; row < board->size; ++row)
        for (col = 0; col < board->size; ++col) {
            Move move = {row, col};
            int priority;
            own_stones += board_at(board, move) == side;
            if (!rules_is_legal(rules, board, move, side)) continue;
            priority = limits->use_window_ordering ?
                evaluate_move_order_windows(board, move, side, active_weights) :
                evaluate_move_order(board, move, side, active_weights);
            if (result->move.row < 0 || priority > fallback_priority) {
                result->move = move;
                fallback_priority = priority;
            }
        }
    if (result->move.row < 0) { free(sp); return AI_NO_MOVE; }
    position_init(&sp->position, board, rules, active_weights,
                  limits->use_incremental, limits->use_fast_threats, result);
    sp->position.window_ordering = limits->use_window_ordering;
    if (limits->use_nn) position_enable_nn(&sp->position);
    result->score = position_evaluate(&sp->position, side);
    prev_score = result->score;
    use_persistent_tt = (limits->use_modern_search && limits->tt_mb > 0);
    if (use_persistent_tt) {
        sp->table = acquire_persistent_tt(board, rules, limits, active_weights);
    } else {
        tt_init(&local_table, limits->tt_mb);
        sp->table = &local_table;
    }
    result->tt_bytes = sp->table ? sp->table->count * sizeof(TTBucket) : 0;
    root_ext = limits->use_modern_search ? 15 : 2;
    modern_vct = (limits->use_modern_search && limits->time_limit_ms >= 100 && !limits->vct_depth &&
                  (rules->capabilities & (RULES_LOCAL_LINES | RULES_STABLE_WIN_POINTS)));
    /* Instant move on an immediate own win or a single forced legal block under timed play. */
    if (limits->use_modern_search && limits->time_limit_ms > 0) {
        Move wins[GOMOKU_MAX_CELLS], blocks[GOMOKU_MAX_CELLS];
        int own_w = position_wins(&sp->position, side, wins);
        if (own_w > 0) {
            int k;
            for (k = 0; k < own_w; ++k)
                if (rules_is_legal(rules, &sp->position.board, wins[k], side)) {
                    result->move = wins[k];
                    result->score = AI_MATE_SCORE - 1;
                    result->completed_depth = 1;
                    sp->budget.stop = AI_STOP_TACTIC;
                    goto done;
                }
        } else {
            int enemy_w = position_wins(&sp->position, stone_other(side), blocks);
            if (enemy_w == 1 && rules_is_legal(rules, &sp->position.board, blocks[0], side)) {
                result->move = blocks[0];
                result->completed_depth = 1;
                sp->budget.stop = AI_STOP_TACTIC;
                goto done;
            }
        }
    }
    if (own_stones >= 3 && limits->vcf_depth && limits->vcf_nodes && !budget_check(&sp->budget)) {
        uint64_t cap = limits->vcf_nodes, time_cap = 0;
        VcfResult proof;
        if (limits->node_limit && cap > limits->node_limit / 4) cap = limits->node_limit / 4;
        if (limits->time_limit_ms) {
            uint64_t elapsed = limits->now_ms(limits->clock_context) - sp->budget.started;
            if (elapsed < limits->time_limit_ms) time_cap = (limits->time_limit_ms - elapsed) / 4;
            if (!time_cap) cap = 0;
        }
        if (cap) {
            vcf_search(&sp->position, side, &sp->budget, limits->vcf_depth, cap, time_cap, &proof);
            result->vcf_status = proof.status;
            result->vcf_nodes = proof.nodes;
            if (proof.status == VCF_WIN) {
                result->move = proof.line[0];
                result->score = AI_MATE_SCORE - proof.length;
                result->pv_length = proof.length;
                memcpy(result->pv, proof.line, (size_t)proof.length * sizeof(Move));
                sp->budget.stop = AI_STOP_VCF;
                goto done;
            }
        }
    }
    if (modern_vct && own_stones >= 3 && !budget_check(&sp->budget)) {
        VcfResult proof;
        uint64_t elapsed = limits->now_ms(limits->clock_context) - sp->budget.started;
        uint64_t rem = elapsed < limits->time_limit_ms ? (limits->time_limit_ms - elapsed) : 0;
        uint64_t vcf_tcap = rem / 25;
        uint64_t vct_tcap = rem * 8 / 100;
        int length = 0;
        if (vcf_tcap > 15) vcf_tcap = 15;
        if (vcf_tcap >= 2) {
            vcf_search(&sp->position, side, &sp->budget, 12, 12000, vcf_tcap, &proof);
            result->vcf_nodes += proof.nodes;
            if (proof.status == VCF_WIN && !sp->budget.aborted) {
                result->move = proof.line[0];
                result->score = AI_MATE_SCORE - proof.length;
                result->pv_length = proof.length;
                memcpy(result->pv, proof.line, (size_t)proof.length * sizeof(Move));
                sp->budget.stop = AI_STOP_VCF;
                goto done;
            }
        }
        /* When >= 3 SMP threads are active, offload long DF-PN to a dedicated worker
         * so the main thread starts Alpha-Beta immediately. */
        if (limits->threads < 3) {
            if (vct_tcap > 100) vct_tcap = 100;
            if (vct_tcap >= 5 && !budget_check(&sp->budget)) {
                vct_search(&sp->position, side, &sp->budget, 14, 50000, vct_tcap, &proof);
                result->vct_nodes += proof.nodes;
                if (proof.status == VCF_WIN && !refuted_by_vcf(sp, side, proof.line[0], &length) &&
                    !sp->budget.aborted) {
                    result->move = proof.line[0];
                    result->score = AI_MATE_SCORE - proof.length;
                    result->pv_length = proof.length;
                    memcpy(result->pv, proof.line, (size_t)proof.length * sizeof(Move));
                    sp->budget.stop = AI_STOP_VCF;
                    goto done;
                }
            }
        }
    }
    if (own_stones >= 2 && limits->vct_depth && !budget_check(&sp->budget)) {
        VcfResult proof;
        uint64_t time_cap, cap = vct_allowance(sp, &time_cap);
        int length = 0;
        if (cap) {
            vct_search(&sp->position, side, &sp->budget, limits->vct_depth, cap, time_cap, &proof);
            result->vct_nodes += proof.nodes;
            /* The forcing search is not a proof: at least rule out a four sequence in reply. */
            if (proof.status == VCF_WIN && !refuted_by_vcf(sp, side, proof.line[0], &length) &&
                !sp->budget.aborted) {
                result->move = proof.line[0];
                result->score = AI_MATE_SCORE - proof.length;
                result->pv_length = proof.length;
                memcpy(result->pv, proof.line, (size_t)proof.length * sizeof(Move));
                sp->budget.stop = AI_STOP_VCF;
                goto done;
            }
        }
    }
    /* Launch Lazy SMP worker threads sharing the lockless TT. */
    num_threads = limits->threads > 1 ? limits->threads : 1;
    if (limits->use_modern_search && num_threads > 1 && !limits->node_limit &&
        sp->table && sp->table->count && (!limits->time_limit_ms || limits->time_limit_ms >= 30)) {
        if (limits->time_limit_ms > 20)
            sp->budget.soft_limit_ms = limits->time_limit_ms - 8;
        sp->budget.shared_stop = &shared_stop;
        num_workers = num_threads - 1;
        for (w = 0; w < num_workers; ++w) {
            Search *ws = (Search *)calloc(1, sizeof(*ws));
            if (!ws) { num_workers = w; break; }
            ws->position = sp->position;
            ws->position.stats = &workers[w].stats;
            ws->budget.limits = limits;
            ws->budget.stats = &workers[w].stats;
            ws->budget.started = sp->budget.started;
            ws->budget.soft_limit_ms = sp->budget.soft_limit_ms;
            ws->budget.shared_stop = &shared_stop;
            ws->table = sp->table;
            ws->shared_excluded = &shared_excluded;
            ws->principal_move = move_none();
            ws->safe_move = move_none();
            ws->worker_id = w + 1;
            init_search_heuristics(ws);
            workers[w].sp = ws;
            workers[w].best_move = move_none();
            workers[w].side = side;
            workers[w].root_ext = root_ext;
            workers[w].max_depth = limits->max_depth;
            workers[w].run_deep_vct = (modern_vct && own_stones >= 3 && num_threads >= 3 && w == num_workers - 1);
            workers[w].root_eval = workers[w].run_deep_vct ? position_evaluate(&sp->position, side) : 0;
            workers[w].vct_table = workers[w].run_deep_vct ? acquire_persistent_vct_table() : NULL;
            workers[w].shared_stop = &shared_stop;
#ifdef _WIN32
            thread_handles[w] = CreateThread(NULL, 4 * 1024 * 1024, smp_thread_entry, &workers[w], 0, NULL);
            if (!thread_handles[w]) { free(ws); workers[w].sp = NULL; num_workers = w; break; }
#else
            thread_started[w] = (pthread_create(&thread_handles[w], NULL, smp_thread_entry, &workers[w]) == 0);
            if (!thread_started[w]) { free(ws); workers[w].sp = NULL; num_workers = w; break; }
#endif
        }
    }
    for (depth = 1; depth <= limits->max_depth; ++depth) {
        Move best = result->move;
        int score;
        int length = 0;
        if (!limits->use_modern_search || depth < 4 ||
            prev_score >= AI_MATE_SCORE / 2 || prev_score <= -AI_MATE_SCORE / 2) {
            score = negamax(sp, side, depth, -AI_MATE_SCORE, AI_MATE_SCORE, 0, root_ext, &best);
        } else {
            int delta = limits->use_nn ? 260 : 800;
            int alpha = prev_score - delta;
            int beta = prev_score + delta;
            if (alpha < -AI_MATE_SCORE) alpha = -AI_MATE_SCORE;
            if (beta > AI_MATE_SCORE) beta = AI_MATE_SCORE;
            for (;;) {
                score = negamax(sp, side, depth, alpha, beta, 0, root_ext, &best);
                if (sp->budget.aborted || sp->root_exhausted) break;
                if (score <= alpha) {
                    alpha = delta > 6000 ? -AI_MATE_SCORE : (alpha - delta < -AI_MATE_SCORE ? -AI_MATE_SCORE : alpha - delta);
                    delta *= 2;
                } else if (score >= beta) {
                    beta = delta > 6000 ? AI_MATE_SCORE : (beta + delta > AI_MATE_SCORE ? AI_MATE_SCORE : beta + delta);
                    delta *= 2;
                } else {
                    break;
                }
            }
        }
        if (sp->budget.aborted) break;
        if (sp->root_exhausted) {
            give_up(sp, side, result);
            break;
        }
        result->move = best;
        result->score = score;
        prev_score = score;
        result->completed_depth = depth;
        sp->principal_move = best;
        if (score > AI_MATE_SCORE / 2) {
            /* A selective search is not a proof: before trusting the win,
             * make sure the opponent has no forced four sequence in reply. */
            if (limits->verify_wins && refuted_by_vcf(sp, side, best, &length)) {
                Move fallback;
                int has_verified_safe = (limits->use_modern_search && sp->safe_move.row >= 0 &&
                                         !root_excluded(sp, sp->safe_move));
                publish_root_excluded(sp, best, length);
                ++result->verify_rejections;
                fallback = has_verified_safe ? sp->safe_move : unrefuted_fallback(sp, side);
                if (result->verify_rejections == AI_MAX_REJECTIONS || fallback.row < 0) {
                    give_up(sp, side, result);
                    break;
                }
                if (!limits->use_modern_search && sp->table) tt_clear(sp->table);
                sp->principal_move = has_verified_safe ? sp->safe_move : move_none();
                result->move = fallback;
                result->score = position_evaluate(&sp->position, side);
                prev_score = result->score;
                result->completed_depth = 0;
                depth = 0;
                continue;
            }
            if (!limits->use_modern_search || score >= AI_MATE_SCORE - 3) {
                sp->budget.stop = AI_STOP_TACTIC;
                break;
            }
            /* 现代模式下对远距选择性 Mate 先用快速 VCT 实证；未实证时不盲目早停，继续迭代加深！ */
            if (modern_vct && depth >= 4) {
                uint64_t elapsed = limits->now_ms(limits->clock_context) - sp->budget.started;
                uint64_t rem = elapsed < limits->time_limit_ms ? (limits->time_limit_ms - elapsed) : 0;
                if (rem > 80u) {
                    VcfResult confirm;
                    uint64_t tcap = rem / 6;
                    if (tcap > 40u) tcap = 40u;
                    vct_search(&sp->position, side, &sp->budget, 14, 40000u, tcap, &confirm);
                    result->vct_nodes += confirm.nodes;
                    if (confirm.status == VCF_WIN && !sp->budget.aborted &&
                        !refuted_by_vcf(sp, side, confirm.line[0], &length) && !sp->budget.aborted) {
                        result->move = confirm.line[0];
                        result->score = AI_MATE_SCORE - confirm.length;
                        result->pv_length = confirm.length;
                        memcpy(result->pv, confirm.line, (size_t)confirm.length * sizeof(Move));
                        sp->budget.stop = AI_STOP_VCF;
                        break;
                    }
                }
            }
        }
        /* A losing score is no reason to stop: deeper iterations look for
         * the longest resistance. Without verification keep v0.5.2 behavior. */
        if (score < -AI_MATE_SCORE / 2 && !limits->verify_wins) {
            sp->budget.stop = AI_STOP_TACTIC;
            break;
        }
        /* Before settling on a move, make sure it does not hand the opponent
         * a forcing win the fixed-depth search cannot see. Each distinct
         * best move is checked once. */
        if (limits->vct_depth && score >= -AI_MATE_SCORE / 2 && !move_equal(best, sp->safe_move)) {
            if (loses_to_vct(sp, side, best, &length)) {
                Move fallback;
                publish_root_excluded(sp, best, length);
                ++result->vct_rejections;
                fallback = unrefuted_fallback(sp, side);
                if (result->vct_rejections == AI_MAX_VCT_REJECTIONS || fallback.row < 0) {
                    give_up(sp, side, result);
                    break;
                }
                if (!limits->use_modern_search && sp->table) tt_clear(sp->table);
                sp->principal_move = move_none();
                result->move = fallback;
                result->score = position_evaluate(&sp->position, side);
                prev_score = result->score;
                result->completed_depth = 0;
                depth = 0;
                continue;
            }
            if (sp->budget.aborted) break;
            sp->safe_move = best;
        } else if (modern_vct && !vct_defense_exhausted && depth >= 5 &&
                   score >= -AI_MATE_SCORE / 2 && score <= AI_MATE_SCORE / 2 &&
                   sp->excluded_count < (AI_MAX_REJECTIONS + AI_MAX_VCT_REJECTIONS)) {
            int same_as_safe = move_equal(best, sp->safe_move);
            /* Unproved (VCF_UNKNOWN) safe_move gets 1 deeper recheck after +3 plies so 40k-capped
             * shallow misses (e.g. 60k-node opponent kills) cannot hide behind a false safe stamp. */
            int need_recheck = (same_as_safe && !sp->safe_move_proven && !sp->safe_move_rechecked &&
                                depth >= sp->safe_move_checked_depth + 3);
            if (!same_as_safe || need_recheck) {
                uint64_t elapsed = limits->now_ms(limits->clock_context) - sp->budget.started;
                uint64_t rem = elapsed < limits->time_limit_ms ? (limits->time_limit_ms - elapsed) : 0;
                uint64_t min_rem = need_recheck ? 120u : 25u;
                if (rem > min_rem) {
                    int long_time = (limits->time_limit_ms >= 2500u);
                    int enemy_active = (sp->position.use_nn && sp->position.board.move_count >= 20 &&
                                        enemy_has_open_four_threat(&sp->position, stone_other(side)));
                    int dense_pressure = (limits->time_limit_ms >= 900u && sp->position.board.move_count >= 20 &&
                                          (score < -250 || enemy_active));
                    int boosted = (dense_pressure || need_recheck);
                    int def_depth = (long_time ? 16 : 14) + (boosted ? 2 : 0);
                    uint64_t def_tcap = rem > 100u ? (rem / 6u) : (rem / 4u);
                    uint64_t def_ncap = result->vct_rejections < 4
                        ? (long_time ? (boosted ? 160000u : 80000u) : (boosted ? 90000u : 48000u))
                        : (long_time ? (boosted ? 80000u : 40000u) : (boosted ? 48000u : 24000u));
                    uint64_t def_tmax = result->vct_rejections < 4
                        ? (long_time ? (boosted ? 115u : 70u) : (boosted ? 60u : 45u))
                        : (long_time ? (boosted ? 60u : 35u) : (boosted ? 35u : 20u));
                    VcfResult def_proof;
                    VcfStatus def_status;
                    memset(&def_proof, 0, sizeof(def_proof));
                    if (def_tcap > def_tmax) def_tcap = def_tmax;
                    if (def_tcap < 6u) def_tcap = 6u;
                    def_status = loses_to_vct_budgeted(sp, side, best, def_depth, def_ncap, def_tcap, &length, &def_proof);
                    if (def_status == VCF_WIN) {
                        Move fallback;
                        int has_verified_safe;
                        if (same_as_safe) {
                            sp->safe_move = move_none();
                            sp->safe_move_proven = 0;
                            sp->safe_move_rechecked = 0;
                        }
                        has_verified_safe = (sp->safe_move.row >= 0 && !root_excluded(sp, sp->safe_move));
                        record_vct_defense_hotspots(sp, &def_proof);
                        publish_root_excluded(sp, best, length);
                        ++result->vct_rejections;
                        fallback = has_verified_safe ? sp->safe_move : unrefuted_fallback(sp, side);
                        if (result->vct_rejections == AI_MAX_VCT_REJECTIONS || fallback.row < 0) {
                            /* 绝不 30ms 早退摆烂：保留最长抵抗着法，清空排除并用剩余时间继续满血深搜！ */
                            int best_i = 0, k;
                            for (k = 1; k < sp->excluded_count; ++k)
                                if (sp->refutation_length[k] > sp->refutation_length[best_i]) best_i = k;
                            result->move = has_verified_safe ? sp->safe_move : sp->excluded[best_i];
                            sp->principal_move = result->move;
                            sp->excluded_count = 0;
                            shared_excluded.excluded_count = 0;
                            sp->root_exhausted = 0;
                            sp->safe_move = move_none();
                            sp->safe_move_proven = 0;
                            sp->safe_move_rechecked = 0;
                            vct_defense_exhausted = 1;
                            prev_score = position_evaluate(&sp->position, side);
                            result->score = prev_score;
                            continue;
                        }
                        /* 保留此前已通过防守 VCT 验毒的 safe_move 兜底，杜绝残余时间超时落出 0 层静默盲着！ */
                        sp->principal_move = has_verified_safe ? sp->safe_move : move_none();
                        result->move = fallback;
                        result->score = position_evaluate(&sp->position, side);
                        prev_score = result->score;
                        /* 保留预热好的共享 TT，从第 5 层快速爬升，确保短残余时间内必产深搜替代着。 */
                        depth = depth > 6 ? 5 : 0;
                        continue;
                    }
                    if (sp->budget.aborted) break;
                    sp->safe_move = best;
                    sp->safe_move_proven = (def_status == VCF_NOT_FOUND);
                    sp->safe_move_checked_depth = depth;
                    sp->safe_move_rechecked = need_recheck ? 1 : 0;
                }
            }
        }
    }
    if (num_workers > 0) {
        shared_stop = 1;
#ifdef _WIN32
        WaitForMultipleObjects((DWORD)num_workers, thread_handles, TRUE, INFINITE);
        for (w = 0; w < num_workers; ++w) CloseHandle(thread_handles[w]);
#else
        for (w = 0; w < num_workers; ++w)
            if (thread_started[w]) pthread_join(thread_handles[w], NULL);
#endif
        {
            int best_w = -1;
            int best_w_depth = result->completed_depth;
            int best_w_score = result->score;
            for (w = 0; w < num_workers; ++w) {
                result->nodes += workers[w].stats.nodes;
                result->tt_hits += workers[w].stats.tt_hits;
                result->tt_cutoffs += workers[w].stats.tt_cutoffs;
                result->vct_nodes += workers[w].stats.vct_nodes;
                if (workers[w].stats.seldepth > result->seldepth)
                    result->seldepth = workers[w].stats.seldepth;
                if (workers[w].vct_win && result->score <= AI_MATE_SCORE / 2) {
                    result->move = workers[w].vct_proof.line[0];
                    result->score = AI_MATE_SCORE - workers[w].vct_proof.length;
                    result->pv_length = workers[w].vct_proof.length;
                    memcpy(result->pv, workers[w].vct_proof.line,
                           (size_t)workers[w].vct_proof.length * sizeof(Move));
                    sp->budget.stop = AI_STOP_VCF;
                    best_w = -1;
                } else if (workers[w].mate_win && result->score <= AI_MATE_SCORE / 2 &&
                           !root_excluded(sp, workers[w].mate_move)) {
                    result->move = workers[w].mate_move;
                    result->score = workers[w].mate_score;
                    if (workers[w].mate_depth > result->completed_depth)
                        result->completed_depth = workers[w].mate_depth;
                    sp->budget.stop = AI_STOP_TACTIC;
                    best_w = -1;
                } else if (result->score <= AI_MATE_SCORE / 2 && sp->budget.stop != AI_STOP_VCF &&
                           sp->budget.stop != AI_STOP_TACTIC && workers[w].best_move.row >= 0 &&
                           !root_excluded(sp, workers[w].best_move) &&
                           workers[w].best_score > -AI_MATE_SCORE / 2 &&
                           workers[w].best_score < AI_MATE_SCORE / 2) {
                    int same_as_safe = (sp->safe_move.row >= 0 && move_equal(workers[w].best_move, sp->safe_move));
                    int safer_gain = (workers[w].best_depth >= best_w_depth + 2) ||
                                     (workers[w].best_depth > best_w_depth &&
                                      (same_as_safe || workers[w].best_score >= best_w_score + 120));
                    if (safer_gain && (!result->vct_rejections || same_as_safe)) {
                        best_w = w;
                        best_w_depth = workers[w].best_depth;
                        best_w_score = workers[w].best_score;
                    }
                }
            }
            if (best_w >= 0 && result->score <= AI_MATE_SCORE / 2 &&
                sp->budget.stop != AI_STOP_VCF && sp->budget.stop != AI_STOP_TACTIC) {
                result->move = workers[best_w].best_move;
                result->score = workers[best_w].best_score;
                result->completed_depth = workers[best_w].best_depth;
            }
            for (w = 0; w < num_workers; ++w) free(workers[w].sp);
        }
    }
done:
    result->stop = sp->budget.stop;
    if (limits->now_ms) result->elapsed_ms = limits->now_ms(limits->clock_context) - sp->budget.started;
    if (!use_persistent_tt) tt_destroy(&local_table);
    free(sp);
    return AI_OK;
}

AIStatus ai_find_vcf(const Board *board, Stone side, const RuleSet *rules,
                     const SearchLimits *limits, VcfResult *result)
{
    SearchPosition *position;
    SearchResult stats;
    SearchBudget budget;
    EvaluationWeights weights = evaluation_default_weights();
    if (!result) return AI_INVALID_ARGUMENT;
    memset(result, 0, sizeof(*result));
    if (!board || board->size < GOMOKU_MIN_SIZE || board->size > GOMOKU_MAX_SIZE ||
        stone_other(side) == STONE_EMPTY || !rules_valid(rules) || !valid_limits(limits)) return AI_INVALID_ARGUMENT;
    if (rules_position_result(rules, board) != GAME_ONGOING) return AI_NO_MOVE;
    position = (SearchPosition *)calloc(1, sizeof(*position));
    if (!position) return AI_NO_MOVE;
    memset(&stats, 0, sizeof(stats));
    memset(&budget, 0, sizeof(budget));
    budget.limits = limits;
    budget.stats = &stats;
    if (limits->now_ms) budget.started = limits->now_ms(limits->clock_context);
    position_init(position, board, rules, &weights, limits->use_incremental, limits->use_fast_threats, &stats);
    position->window_ordering = limits->use_window_ordering;
    if (limits->use_nn) position_enable_nn(position);
    vcf_search(position, side, &budget, limits->vcf_depth, limits->vcf_nodes, 0, result);
    free(position);
    return AI_OK;
}
