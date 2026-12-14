/* Forcing search with fours and open threes (VCT) using DF-PN.
 *
 * The attacker only plays moves after which it threatens to win: it has a
 * winning point (a four) or a move that makes two winning points (an open
 * three). The defender only answers with moves that can meet the threat, or
 * with fours of its own. A win is reported when every such answer loses.
 *
 * DF-PN (Depth-First Proof-Number Search) prioritises branches with minimal
 * proof number (OR / attacker) and minimal disproof number (AND / defender),
 * sharing sub-positions in a reusable epoch-tagged transposition table. */
#include "search_internal.h"
#include <stdlib.h>
#include <string.h>

#define DFPN_TABLE_BITS 19
#define DFPN_TABLE_SIZE (1u << DFPN_TABLE_BITS)
#define DFPN_TABLE_MASK (DFPN_TABLE_SIZE - 1u)
#define DFPN_INF 100000000u
#define DFPN_MAX_PLY 72

typedef struct {
    uint64_t key;
    uint32_t pn;
    uint32_t dn;
    uint32_t epoch;
    Move best_move;
    signed char depth;
    unsigned char win_moves;
    unsigned char disproved_depth;
    unsigned char flags; /* bit 0: has_proof (pn==0), bit 1: has_disproof (dn==0) */
} DfpnEntry;

static DfpnEntry *dfpn_shared_table;
static uint32_t dfpn_shared_epoch;
static int dfpn_cleanup_registered;

static void dfpn_cleanup(void)
{
    free(dfpn_shared_table);
    dfpn_shared_table = NULL;
}

static DfpnEntry *dfpn_acquire_table(uint32_t *out_epoch)
{
    if (!dfpn_shared_table) {
        dfpn_shared_table = (DfpnEntry *)calloc(DFPN_TABLE_SIZE, sizeof(DfpnEntry));
        dfpn_shared_epoch = 1;
        if (!dfpn_cleanup_registered) {
            atexit(dfpn_cleanup);
            dfpn_cleanup_registered = 1;
        }
    } else if (++dfpn_shared_epoch == 0) {
        memset(dfpn_shared_table, 0, DFPN_TABLE_SIZE * sizeof(DfpnEntry));
        dfpn_shared_epoch = 1;
    }
    *out_epoch = dfpn_shared_epoch;
    return dfpn_shared_table;
}

typedef struct {
    Move move;
    int score;
    uint32_t pn;
    uint32_t dn;
    unsigned char win_moves;
    unsigned char is_four;
} DfpnChild;

typedef struct {
    SearchPosition *position;
    SearchBudget *budget;
    uint64_t nodes, node_cap, started, time_cap;
    DfpnEntry *table;
    uint32_t epoch;
    int aborted;
    int incomplete;
} Dfpn;

static uint32_t sat_add(uint32_t a, uint32_t b)
{
    if (a >= DFPN_INF || b >= DFPN_INF) return DFPN_INF;
    return a + b >= DFPN_INF ? DFPN_INF : a + b;
}

static uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }

static int stopped(Dfpn *search)
{
    const SearchLimits *limits = search->budget->limits;
    if (search->aborted) return 1;
    if (search->nodes >= search->node_cap || budget_check(search->budget)) {
        search->aborted = 1;
        return 1;
    }
    if (search->time_cap && (search->nodes & 31u) == 0 &&
        limits->now_ms(limits->clock_context) - search->started >= search->time_cap) {
        search->aborted = 1;
        return 1;
    }
    return 0;
}

static uint64_t node_key(const SearchPosition *position, Stone side, int is_or)
{
    uint64_t key = position_key(position, side);
    if (!is_or) key ^= UINT64_C(0x5555555555555555);
    return key;
}

static uint64_t node_key_after(const SearchPosition *position, Move move, Stone moved_side, Stone next_side, int is_or)
{
    uint64_t key = position_after_move_key(position, move, moved_side, next_side);
    if (!is_or) key ^= UINT64_C(0x5555555555555555);
    return key;
}

static int cell_is_four(const SearchPosition *position, Move move, Stone side)
{
    if (position->use_nn) {
        unsigned bit = side == STONE_BLACK ? NN_FLAG_BLACK_FOUR : NN_FLAG_WHITE_FOUR;
        return (nn_cell_flags(&position->nn, move) & bit) != 0;
    }
    return evaluate_creates_four(&position->board, move, side);
}

static int cell_is_open_three(const SearchPosition *position, Move move, Stone side)
{
    if (position->use_nn) {
        unsigned bit = side == STONE_BLACK ? NN_FLAG_BLACK_OPEN_THREE : NN_FLAG_WHITE_OPEN_THREE;
        return (nn_cell_flags(&position->nn, move) & bit) != 0;
    }
    return evaluate_creates_open_three(&position->board, move, side);
}

static int cell_has_two_four_points(const SearchPosition *position, Move move, Stone side)
{
    if (position->use_nn)
        return nn_cell_has_two_four_points(&position->nn, move, side);
    return evaluate_four_points(&position->board, move, side) >= 2;
}

static int child_better(const DfpnChild *a, const DfpnChild *b)
{
    if (a->score != b->score) return a->score > b->score;
    if (a->move.row != b->move.row) return a->move.row < b->move.row;
    return a->move.col < b->move.col;
}

static void sort_children(DfpnChild *items, int count)
{
    int i;
    for (i = 1; i < count; ++i) {
        DfpnChild key = items[i];
        int j = i;
        while (j > 0 && child_better(&key, &items[j - 1])) {
            items[j] = items[j - 1];
            --j;
        }
        items[j] = key;
    }
}

static int cell_idx(const SearchPosition *position, Move move)
{
    return move.row * position->board.size + move.col;
}

static void add_answer(const SearchPosition *position, Move move, unsigned char *listed, Move *answers, int *count)
{
    int idx = cell_idx(position, move);
    if (listed[idx]) return;
    listed[idx] = 1;
    answers[(*count)++] = move;
}

/* Compute the exact intersection of defence sets R_k = {m_k} U wins(m_k) over
 * all attacker moves m_k that create >= 2 winning points (open four / double four).
 * Any non-counter-four defence MUST lie in this intersection, otherwise the attacker
 * plays an unblocked m_k on the next turn for an immediate double-win threat.
 * Returns 0 when no such threat exists, or 1 when at least one threat exists (with
 * *count possibly 0 if two disjoint threats share no common blocking point). */
static int open_four_defenses(SearchPosition *position, Stone attacker,
                              unsigned char *listed, Move *answers, int *count,
                              Move *rep_move)
{
    Move wins[GOMOKU_MAX_CELLS];
    Move inter[GOMOKU_MAX_CELLS];
    int inter_count = 0;
    int size = position->board.size;
    int row, col, i, found = 0;
    int use_nn = position->use_nn;
    unsigned atk_four_bit = attacker == STONE_BLACK ? NN_FLAG_BLACK_FOUR : NN_FLAG_WHITE_FOUR;
    if (rep_move) *rep_move = move_none();
    for (row = 0; row < size; ++row) {
        const unsigned short *nb_row = position->incremental ? (position->neighbors + row * GOMOKU_MAX_SIZE) : NULL;
        for (col = 0; col < size; ++col) {
            Move move = {row, col};
            PositionUndo undo;
            int made;
            if (position->board.cells[row][col] != STONE_EMPTY) continue;
            if (nb_row && !nb_row[col]) continue;
            if (use_nn) {
                if (!(nn_cell_flags(&position->nn, move) & atk_four_bit)) continue;
            } else if (!nb_row) {
                if (!position_nearby(position, move)) continue;
            }
            if (!cell_has_two_four_points(position, move, attacker)) continue;
            if (!rules_is_legal(position->rules, &position->board, move, attacker)) continue;
            position_make_vct(position, move, attacker, &undo);
            made = position_wins(position, attacker, wins);
            position_unmake_vct(position, &undo);
            if (made < 2) continue;
            if (!found) {
                unsigned char seen_first[GOMOKU_MAX_CELLS] = {0};
                int midx = cell_idx(position, move);
                found = 1;
                seen_first[midx] = 1;
                inter[inter_count++] = move;
                for (i = 0; i < made; ++i) {
                    int widx = cell_idx(position, wins[i]);
                    if (!seen_first[widx]) {
                        seen_first[widx] = 1;
                        inter[inter_count++] = wins[i];
                    }
                }
                if (rep_move) *rep_move = move;
            } else {
                unsigned char req_mask[GOMOKU_MAX_CELLS] = {0};
                int kept = 0;
                req_mask[cell_idx(position, move)] = 1;
                for (i = 0; i < made; ++i) req_mask[cell_idx(position, wins[i])] = 1;
                for (i = 0; i < inter_count; ++i) {
                    if (req_mask[cell_idx(position, inter[i])])
                        inter[kept++] = inter[i];
                }
                inter_count = kept;
                if (inter_count == 0) goto done_scan;
            }
        }
    }
done_scan:
    if (!found) return 0;
    for (i = 0; i < inter_count; ++i)
        add_answer(position, inter[i], listed, answers, count);
    return 1;
}

static Move find_open_four_win_move(SearchPosition *position, Stone attacker)
{
    Move wins[GOMOKU_MAX_CELLS];
    int size = position->board.size;
    int row, col;
    for (row = 0; row < size; ++row)
        for (col = 0; col < size; ++col) {
            Move move = {row, col};
            PositionUndo undo;
            int made;
            if (position->board.cells[row][col] != STONE_EMPTY) continue;
            if (!position_nearby(position, move)) continue;
            if (!cell_has_two_four_points(position, move, attacker)) continue;
            if (!rules_is_legal(position->rules, &position->board, move, attacker)) continue;
            position_make_vct(position, move, attacker, &undo);
            made = position_wins(position, attacker, wins);
            position_unmake_vct(position, &undo);
            if (made >= 2) return move;
        }
    return move_none();
}

static Move any_legal(SearchPosition *position, Stone side)
{
    int size = position->board.size;
    int row, col;
    for (row = 0; row < size; ++row)
        for (col = 0; col < size; ++col) {
            if (position->board.cells[row][col] == STONE_EMPTY) {
                Move move = {row, col};
                if (rules_is_legal(position->rules, &position->board, move, side)) return move;
            }
        }
    return move_none();
}

static void tt_read(const Dfpn *search, uint64_t key, int depth,
                    uint32_t *pn, uint32_t *dn, unsigned char *win_moves, Move *best_move)
{
    if (search->table) {
        const DfpnEntry *e = &search->table[(key >> 6) & DFPN_TABLE_MASK];
        if (e->epoch == search->epoch && e->key == key) {
            if ((e->flags & 1u) && (int)e->win_moves <= depth) {
                *pn = 0;
                *dn = DFPN_INF;
                *win_moves = e->win_moves;
                if (best_move) *best_move = e->best_move;
                return;
            }
            if ((e->flags & 2u) && (int)e->disproved_depth >= depth) {
                *pn = DFPN_INF;
                *dn = 0;
                *win_moves = 255;
                if (best_move) *best_move = move_none();
                return;
            }
            if (e->depth == depth && e->pn > 0 && e->dn > 0) {
                *pn = e->pn;
                *dn = e->dn;
                *win_moves = 255;
                if (best_move) *best_move = e->best_move;
                return;
            }
        }
    }
    *pn = 1;
    *dn = 1;
    *win_moves = 255;
    if (best_move) *best_move = move_none();
}

static void tt_write(Dfpn *search, uint64_t key, int depth,
                     uint32_t pn, uint32_t dn, unsigned char win_moves, Move best_move)
{
    DfpnEntry *e;
    if (!search->table) return;
    e = &search->table[(key >> 6) & DFPN_TABLE_MASK];
    if (e->epoch != search->epoch || e->key != key) {
        e->key = key;
        e->epoch = search->epoch;
        e->pn = pn;
        e->dn = dn;
        e->best_move = best_move;
        e->depth = (signed char)(depth > 127 ? 127 : depth < -128 ? -128 : depth);
        e->win_moves = pn == 0 ? win_moves : 255;
        e->disproved_depth = dn == 0 ? (unsigned char)(depth < 0 ? 0 : depth > 255 ? 255 : depth) : 0;
        e->flags = (unsigned char)((pn == 0 ? 1u : 0u) | (dn == 0 ? 2u : 0u));
        return;
    }
    if (pn == 0) {
        if (!(e->flags & 1u) || win_moves < e->win_moves) {
            e->win_moves = win_moves;
            e->best_move = best_move;
        }
        e->flags |= 1u;
        e->pn = 0;
        e->dn = DFPN_INF;
    } else if (dn == 0) {
        unsigned char dd = (unsigned char)(depth < 0 ? 0 : depth > 255 ? 255 : depth);
        if (!(e->flags & 2u) || dd > e->disproved_depth)
            e->disproved_depth = dd;
        e->flags |= 2u;
        if (!(e->flags & 1u)) {
            e->pn = DFPN_INF;
            e->dn = 0;
        }
    } else {
        /* Do not overwrite a proven/disproven flag for the same key. */
        if (e->depth <= depth || (!(e->flags & 3u))) {
            e->pn = pn;
            e->dn = dn;
            e->depth = (signed char)(depth > 127 ? 127 : depth < -128 ? -128 : depth);
            if (best_move.row >= 0) e->best_move = best_move;
        }
    }
}

static void dfpn_or(Dfpn *search, Stone attacker, int depth, int ply,
                    uint32_t th_pn, uint32_t th_dn,
                    uint32_t *out_pn, uint32_t *out_dn, unsigned char *out_win_moves);

static void dfpn_and(Dfpn *search, Stone defender, int depth, int ply,
                     uint32_t th_pn, uint32_t th_dn,
                     uint32_t *out_pn, uint32_t *out_dn, unsigned char *out_win_moves)
{
    SearchPosition *position = search->position;
    Stone attacker = stone_other(defender);
    uint64_t key = node_key(position, defender, 0);
    Move wins[GOMOKU_MAX_CELLS], answers[GOMOKU_MAX_CELLS];
    unsigned char listed[GOMOKU_MAX_CELLS] = {0};
    DfpnChild children[GOMOKU_MAX_CELLS];
    int count, answer_count = 0, child_count = 0, i, row, col;
    int size = position->board.size;
    Move tt_move = move_none();
    Move rep_defense = move_none();

    tt_read(search, key, depth, out_pn, out_dn, out_win_moves, &tt_move);
    if (*out_pn >= th_pn || *out_dn >= th_dn || *out_pn == 0 || *out_dn == 0) return;
    if (stopped(search) || !budget_enter(search->budget)) { search->aborted = 1; return; }
    ++search->nodes;

    if (ply >= DFPN_MAX_PLY) {
        *out_pn = DFPN_INF; *out_dn = 0; *out_win_moves = 255;
        return;
    }
    if (position_wins(position, defender, wins)) {
        *out_pn = DFPN_INF; *out_dn = 0; *out_win_moves = 255;
        tt_write(search, key, depth, DFPN_INF, 0, 255, move_none());
        return;
    }
    count = position_wins(position, attacker, wins);
    if (count) {
        int block = -1;
        for (i = 0; i < count && block < 0; ++i)
            if (rules_is_legal(position->rules, &position->board, wins[i], defender)) block = i;
        if (count > 1 || block < 0) {
            Move reply = block >= 0 ? wins[block] : any_legal(position, defender);
            if (reply.row < 0) {
                search->incomplete = 1;
                *out_pn = 1; *out_dn = 1; *out_win_moves = 255;
                return;
            }
            *out_pn = 0; *out_dn = DFPN_INF; *out_win_moves = 0;
            tt_write(search, key, depth, 0, DFPN_INF, 0, reply);
            return;
        }
        answers[answer_count++] = wins[block];
    } else {
        if (!open_four_defenses(position, attacker, listed, answers, &answer_count, &rep_defense)) {
            *out_pn = DFPN_INF; *out_dn = 0; *out_win_moves = 255;
            tt_write(search, key, depth, DFPN_INF, 0, 255, move_none());
            return;
        }
        /* Defender counter-fours seize the initiative for one move. */
        {
            int use_nn = position->use_nn;
            unsigned def_four_bit = defender == STONE_BLACK ? NN_FLAG_BLACK_FOUR : NN_FLAG_WHITE_FOUR;
            for (row = 0; row < size; ++row) {
                const unsigned short *nb_row = position->incremental ? (position->neighbors + row * GOMOKU_MAX_SIZE) : NULL;
                for (col = 0; col < size; ++col) {
                    Move move = {row, col};
                    if (position->board.cells[row][col] != STONE_EMPTY) continue;
                    if (nb_row && !nb_row[col]) continue;
                    if (use_nn) {
                        if (!(nn_cell_flags(&position->nn, move) & def_four_bit)) continue;
                    } else {
                        if (!nb_row && !position_nearby(position, move)) continue;
                        if (!cell_is_four(position, move, defender)) continue;
                    }
                    add_answer(position, move, listed, answers, &answer_count);
                }
            }
        }
    }
    for (i = 0; i < answer_count; ++i) {
        if (!rules_is_legal(position->rules, &position->board, answers[i], defender)) continue;
        children[child_count].move = answers[i];
        children[child_count].score = position_move_order_fast(position, answers[i], defender) +
            (move_equal(answers[i], tt_move) ? (1 << 26) : 0);
        children[child_count].pn = 1;
        children[child_count].dn = 1;
        children[child_count].win_moves = 255;
        children[child_count].is_four = 0;
        ++child_count;
    }
    if (!child_count) {
        if (!count) {
            /* Disjoint double-threat (e.g. double open-three) with no legal counter-four:
             * attacker is guaranteed an unblocked open-four on the next turn (needs depth >= 2). */
            if (depth < 2) {
                *out_pn = DFPN_INF; *out_dn = 0; *out_win_moves = 255;
                tt_write(search, key, depth, DFPN_INF, 0, 255, move_none());
                return;
            }
            {
                Move reply = (rep_defense.row >= 0 &&
                              rules_is_legal(position->rules, &position->board, rep_defense, defender))
                    ? rep_defense : any_legal(position, defender);
                if (reply.row >= 0) {
                    *out_pn = 0; *out_dn = DFPN_INF; *out_win_moves = 1;
                    tt_write(search, key, depth, 0, DFPN_INF, 1, reply);
                    return;
                }
            }
        }
        search->incomplete = 1;
        *out_pn = 1; *out_dn = 1; *out_win_moves = 255;
        return;
    }
    if (child_count > 1) sort_children(children, child_count);

    /* Initialise child (pn, dn) from TT in O(1) via incremental hash (no make/unmake). */
    for (i = 0; i < child_count; ++i) {
        uint64_t ckey = node_key_after(position, children[i].move, defender, attacker, 1);
        tt_read(search, ckey, depth - 1, &children[i].pn, &children[i].dn, &children[i].win_moves, NULL);
        if (children[i].dn == 0) {
            *out_pn = DFPN_INF; *out_dn = 0; *out_win_moves = 255;
            tt_write(search, key, depth, DFPN_INF, 0, 255, children[i].move);
            return;
        }
    }

    for (;;) {
        uint32_t sum_pn = 0, min_dn = DFPN_INF, second_dn = DFPN_INF;
        int best_i = 0;
        unsigned char max_win = 0;
        for (i = 0; i < child_count; ++i) {
            sum_pn = sat_add(sum_pn, children[i].pn);
            if (children[i].pn == 0 && children[i].win_moves > max_win)
                max_win = children[i].win_moves;
            if (children[i].dn < min_dn) {
                second_dn = min_dn;
                min_dn = children[i].dn;
                best_i = i;
            } else if (children[i].dn < second_dn) {
                second_dn = children[i].dn;
            }
        }
        if (sum_pn == 0) {
            *out_pn = 0; *out_dn = DFPN_INF; *out_win_moves = max_win;
            tt_write(search, key, depth, 0, DFPN_INF, max_win, children[0].move);
            return;
        }
        if (min_dn == 0) {
            *out_pn = DFPN_INF; *out_dn = 0; *out_win_moves = 255;
            tt_write(search, key, depth, DFPN_INF, 0, 255, children[best_i].move);
            return;
        }
        if (sum_pn >= th_pn || min_dn >= th_dn || stopped(search)) {
            *out_pn = sum_pn; *out_dn = min_dn; *out_win_moves = 255;
            tt_write(search, key, depth, sum_pn, min_dn, 255, children[best_i].move);
            return;
        }
        {
            uint32_t c_th_pn = (th_pn >= DFPN_INF) ? DFPN_INF : (th_pn - sum_pn + children[best_i].pn);
            uint32_t eps = 1u + (second_dn >> 2);
            uint32_t c_th_dn = min_u32(th_dn, sat_add(second_dn, eps));
            uint32_t old_pn = children[best_i].pn, old_dn = children[best_i].dn;
            PositionUndo undo;
            if (c_th_pn <= old_pn) c_th_pn = sat_add(old_pn, 1);
            if (c_th_dn <= old_dn) c_th_dn = sat_add(old_dn, 1);
            position_make_vct(position, children[best_i].move, defender, &undo);
            if (rules_after_move(position->rules, &position->board, children[best_i].move) != GAME_ONGOING) {
                children[best_i].pn = DFPN_INF;
                children[best_i].dn = 0;
            } else {
                dfpn_or(search, attacker, depth - 1, ply + 1, c_th_pn, c_th_dn,
                        &children[best_i].pn, &children[best_i].dn, &children[best_i].win_moves);
            }
            position_unmake_vct(position, &undo);
            if (search->aborted) {
                *out_pn = sum_pn; *out_dn = min_dn; *out_win_moves = 255;
                return;
            }
            if (children[best_i].pn == old_pn && children[best_i].dn == old_dn) {
                *out_pn = sum_pn; *out_dn = min_dn; *out_win_moves = 255;
                return;
            }
        }
    }
}

static void dfpn_or(Dfpn *search, Stone attacker, int depth, int ply,
                    uint32_t th_pn, uint32_t th_dn,
                    uint32_t *out_pn, uint32_t *out_dn, unsigned char *out_win_moves)
{
    SearchPosition *position = search->position;
    Stone defender = stone_other(attacker);
    uint64_t key = node_key(position, attacker, 1);
    Move wins[GOMOKU_MAX_CELLS];
    DfpnChild children[GOMOKU_MAX_CELLS];
    int enemy_count, child_count = 0, size = position->board.size;
    int row, col, i;
    int next_depth;
    Move tt_move = move_none();

    tt_read(search, key, depth, out_pn, out_dn, out_win_moves, &tt_move);
    if (*out_pn >= th_pn || *out_dn >= th_dn || *out_pn == 0 || *out_dn == 0) return;
    if (stopped(search) || !budget_enter(search->budget)) { search->aborted = 1; return; }
    ++search->nodes;

    if (position_wins(position, attacker, wins)) {
        *out_pn = 0; *out_dn = DFPN_INF; *out_win_moves = 0;
        tt_write(search, key, depth, 0, DFPN_INF, 0, wins[0]);
        return;
    }
    if (depth <= 0 || ply >= DFPN_MAX_PLY) {
        *out_pn = DFPN_INF; *out_dn = 0; *out_win_moves = 255;
        tt_write(search, key, depth, DFPN_INF, 0, 255, move_none());
        return;
    }
    enemy_count = position_wins(position, defender, wins);
    if (enemy_count > 1) {
        *out_pn = DFPN_INF; *out_dn = 0; *out_win_moves = 255;
        tt_write(search, key, depth, DFPN_INF, 0, 255, move_none());
        return;
    }
    if (enemy_count == 1) {
        Move block = wins[0];
        if (rules_is_legal(position->rules, &position->board, block, attacker)) {
            children[0].move = block;
            children[0].score = 1 << 28;
            children[0].pn = 1;
            children[0].dn = 1;
            children[0].win_moves = 255;
            children[0].is_four = 1;
            child_count = 1;
        }
    } else {
        int use_nn = position->use_nn;
        unsigned atk_four_bit = attacker == STONE_BLACK ? NN_FLAG_BLACK_FOUR : NN_FLAG_WHITE_FOUR;
        unsigned atk_three_bit = attacker == STONE_BLACK ? NN_FLAG_BLACK_OPEN_THREE : NN_FLAG_WHITE_OPEN_THREE;
        unsigned atk_mask = depth >= 2 ? (atk_four_bit | atk_three_bit) : atk_four_bit;
        for (row = 0; row < size; ++row) {
            const unsigned short *nb_row = position->incremental ? (position->neighbors + row * GOMOKU_MAX_SIZE) : NULL;
            for (col = 0; col < size; ++col) {
                Move move = {row, col};
                int four;
                if (position->board.cells[row][col] != STONE_EMPTY) continue;
                if (nb_row && !nb_row[col]) continue;
                if (use_nn) {
                    unsigned fl = nn_cell_flags(&position->nn, move);
                    if (!(fl & atk_mask)) continue;
                    four = (fl & atk_four_bit) != 0;
                } else {
                    if (!nb_row && !position_nearby(position, move)) continue;
                    four = cell_is_four(position, move, attacker);
                    if (!four && (depth < 2 || !cell_is_open_three(position, move, attacker))) continue;
                }
                if (!rules_is_legal(position->rules, &position->board, move, attacker)) continue;
                children[child_count].move = move;
                children[child_count].score = position_move_order_fast(position, move, attacker) +
                    (four ? (1 << 28) : 0) + (move_equal(move, tt_move) ? (1 << 29) : 0);
                children[child_count].pn = four ? 1u : 2u;
                children[child_count].dn = 1u;
                children[child_count].win_moves = 255;
                children[child_count].is_four = (unsigned char)four;
                ++child_count;
            }
        }
    }
    if (!child_count) {
        *out_pn = DFPN_INF; *out_dn = 0; *out_win_moves = 255;
        tt_write(search, key, depth, DFPN_INF, 0, 255, move_none());
        return;
    }
    if (child_count > 1) sort_children(children, child_count);
    /* Answering a defender four is a forced reply, not a free attacking move. */
    next_depth = enemy_count ? depth + 1 : depth;

    {
        int three_rank = 0;
        for (i = 0; i < child_count; ++i) {
            uint64_t ckey = node_key_after(position, children[i].move, attacker, defender, 0);
            uint32_t c_pn = 1, c_dn = 1;
            unsigned char c_wm = 255;
            tt_read(search, ckey, next_depth, &c_pn, &c_dn, &c_wm, NULL);
            if (c_pn == 0) {
                unsigned char wm = enemy_count ? c_wm : (unsigned char)(c_wm < 254 ? c_wm + 1 : 254);
                if ((int)wm <= depth) {
                    *out_pn = 0; *out_dn = DFPN_INF; *out_win_moves = wm;
                    tt_write(search, key, depth, 0, DFPN_INF, wm, children[i].move);
                    return;
                }
                c_pn = children[i].is_four ? 1u : (uint32_t)(2 + (three_rank >> 1));
                c_dn = 1u;
            } else if (c_dn == 0) {
                children[i].pn = DFPN_INF;
                children[i].dn = 0;
                continue;
            } else if (c_pn == 1u && c_dn == 1u && !children[i].is_four) {
                c_pn = (uint32_t)(2 + (three_rank >> 1));
            }
            if (!children[i].is_four) ++three_rank;
            children[i].pn = c_pn;
            children[i].dn = c_dn;
            children[i].win_moves = c_wm;
        }
    }

    for (;;) {
        uint32_t min_pn = DFPN_INF, second_pn = DFPN_INF, sum_dn = 0;
        int best_i = 0;
        for (i = 0; i < child_count; ++i) {
            sum_dn = sat_add(sum_dn, children[i].dn);
            if (children[i].pn < min_pn) {
                second_pn = min_pn;
                min_pn = children[i].pn;
                best_i = i;
            } else if (children[i].pn < second_pn) {
                second_pn = children[i].pn;
            }
        }
        if (min_pn == 0) {
            unsigned char wm = enemy_count ? children[best_i].win_moves :
                (unsigned char)(children[best_i].win_moves < 254 ? children[best_i].win_moves + 1 : 254);
            *out_pn = 0; *out_dn = DFPN_INF; *out_win_moves = wm;
            tt_write(search, key, depth, 0, DFPN_INF, wm, children[best_i].move);
            return;
        }
        if (sum_dn == 0) {
            *out_pn = DFPN_INF; *out_dn = 0; *out_win_moves = 255;
            tt_write(search, key, depth, DFPN_INF, 0, 255, move_none());
            return;
        }
        if (min_pn >= th_pn || sum_dn >= th_dn || stopped(search)) {
            *out_pn = min_pn; *out_dn = sum_dn; *out_win_moves = 255;
            tt_write(search, key, depth, min_pn, sum_dn, 255, children[best_i].move);
            return;
        }
        {
            uint32_t eps = 1u + (second_pn >> 2);
            uint32_t c_th_pn = min_u32(th_pn, sat_add(second_pn, eps));
            uint32_t c_th_dn = (th_dn >= DFPN_INF) ? DFPN_INF : (th_dn - sum_dn + children[best_i].dn);
            uint32_t old_pn = children[best_i].pn, old_dn = children[best_i].dn;
            PositionUndo undo;
            if (c_th_pn <= old_pn) c_th_pn = sat_add(old_pn, 1);
            if (c_th_dn <= old_dn) c_th_dn = sat_add(old_dn, 1);
            position_make_vct(position, children[best_i].move, attacker, &undo);
            dfpn_and(search, defender, next_depth, ply + 1, c_th_pn, c_th_dn,
                     &children[best_i].pn, &children[best_i].dn, &children[best_i].win_moves);
            position_unmake_vct(position, &undo);
            if (search->aborted) {
                *out_pn = min_pn; *out_dn = sum_dn; *out_win_moves = 255;
                return;
            }
            if (children[best_i].pn == old_pn && children[best_i].dn == old_dn) {
                *out_pn = min_pn; *out_dn = sum_dn; *out_win_moves = 255;
                return;
            }
        }
    }
}

/* Reconstruct a legal representative forcing line ending in an attacker five. */
static int extract_pv(const Dfpn *search, Stone attacker, int depth, VcfResult *proof)
{
    SearchPosition *position = search->position;
    PositionUndo undos[AI_MAX_PV];
    int len = 0, made = 0, is_or = 1, ok = 0;
    Stone defender = stone_other(attacker);
    Move wins[GOMOKU_MAX_CELLS];

    while (len < AI_MAX_PV) {
        if (is_or) {
            Move chosen = move_none();
            if (position_wins(position, attacker, wins)) {
                proof->line[len++] = wins[0];
                ok = 1;
                break;
            }
            if (search->table) {
                uint64_t key = node_key(position, attacker, 1);
                const DfpnEntry *e = &search->table[(key >> 6) & DFPN_TABLE_MASK];
                if (e->epoch == search->epoch && e->key == key && (e->flags & 1u) &&
                    rules_is_legal(position->rules, &position->board, e->best_move, attacker))
                    chosen = e->best_move;
            }
            if (chosen.row < 0)
                chosen = find_open_four_win_move(position, attacker);
            if (chosen.row < 0) break;
            proof->line[len++] = chosen;
            position_make_vct(position, chosen, attacker, &undos[made++]);
            is_or = 0;
        } else {
            Move chosen = move_none();
            int count = position_wins(position, attacker, wins);
            if (count) {
                int block = -1, i;
                for (i = 0; i < count && block < 0; ++i)
                    if (rules_is_legal(position->rules, &position->board, wins[i], defender)) block = i;
                if (count > 1 || block < 0) {
                    Move reply = block >= 0 ? wins[block] : any_legal(position, defender);
                    if (reply.row >= 0 && len + 2 <= AI_MAX_PV) {
                        proof->line[len++] = reply;
                        proof->line[len++] = wins[block == 0 ? 1 : 0];
                        ok = 1;
                    }
                    break;
                }
                chosen = wins[block];
            } else if (search->table) {
                uint64_t key = node_key(position, defender, 0);
                const DfpnEntry *e = &search->table[(key >> 6) & DFPN_TABLE_MASK];
                if (e->epoch == search->epoch && e->key == key && (e->flags & 1u) &&
                    rules_is_legal(position->rules, &position->board, e->best_move, defender))
                    chosen = e->best_move;
            }
            if (chosen.row < 0) {
                Move answers[GOMOKU_MAX_CELLS];
                unsigned char listed[GOMOKU_MAX_CELLS] = {0};
                Move rep = move_none();
                int ac = 0, i;
                open_four_defenses(position, attacker, listed, answers, &ac, &rep);
                for (i = 0; i < ac; ++i)
                    if (rules_is_legal(position->rules, &position->board, answers[i], defender)) {
                        chosen = answers[i];
                        break;
                    }
                if (chosen.row < 0 && rep.row >= 0 &&
                    rules_is_legal(position->rules, &position->board, rep, defender))
                    chosen = rep;
                if (chosen.row < 0) chosen = any_legal(position, defender);
            }
            if (chosen.row < 0)
                chosen = find_open_four_win_move(position, attacker);
            if (chosen.row < 0) break;
            proof->line[len++] = chosen;
            position_make_vct(position, chosen, defender, &undos[made++]);
            is_or = 1;
        }
    }
    (void)depth;
    while (made > 0) position_unmake_vct(position, &undos[--made]);
    if (ok) {
        proof->length = len;
        return 1;
    }
    proof->length = 0;
    return 0;
}

struct VctTable {
    DfpnEntry *entries;
    uint32_t epoch;
};

VctTable *vct_table_create(void)
{
    VctTable *vt = (VctTable *)calloc(1, sizeof(*vt));
    if (!vt) return NULL;
    vt->entries = (DfpnEntry *)calloc(DFPN_TABLE_SIZE, sizeof(DfpnEntry));
    if (!vt->entries) {
        free(vt);
        return NULL;
    }
    vt->epoch = 0;
    return vt;
}

void vct_table_destroy(VctTable *vt)
{
    if (!vt) return;
    free(vt->entries);
    free(vt);
}

static void vct_search_impl(SearchPosition *position, Stone side, SearchBudget *budget,
                            int depth, uint64_t node_cap, uint64_t time_cap_ms,
                            int isolated_table, VctTable *ext_table, VcfResult *result)
{
    Dfpn search;
    uint32_t pn = 1, dn = 1;
    unsigned char win_moves = 255;
    DfpnEntry *private_table = NULL;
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
    if (ext_table && ext_table->entries) {
        if (++ext_table->epoch == 0) {
            memset(ext_table->entries, 0, DFPN_TABLE_SIZE * sizeof(DfpnEntry));
            ext_table->epoch = 1;
        }
        search.table = ext_table->entries;
        search.epoch = ext_table->epoch;
    } else if (isolated_table) {
        private_table = (DfpnEntry *)calloc(DFPN_TABLE_SIZE, sizeof(DfpnEntry));
        search.table = private_table;
        search.epoch = 1;
    } else {
        search.table = dfpn_acquire_table(&search.epoch);
    }

    /* Quick shallow pass finds shortest wins (depth 1..3) immediately and
     * primes the shared TT before running full-depth DF-PN. */
    {
        int pass;
        int shallow_max = depth < 3 ? depth : 3;
        for (pass = 1; pass <= shallow_max; ++pass) {
            pn = 1; dn = 1; win_moves = 255;
            dfpn_or(&search, side, pass, 0, DFPN_INF, DFPN_INF, &pn, &dn, &win_moves);
            if (pn == 0 || search.aborted) break;
        }
        if (pn != 0 && !search.aborted && depth > shallow_max) {
            pn = 1; dn = 1; win_moves = 255;
            dfpn_or(&search, side, depth, 0, DFPN_INF, DFPN_INF, &pn, &dn, &win_moves);
        }
    }
    result->nodes = search.nodes;
    if (pn == 0 && !search.aborted) {
        if (extract_pv(&search, side, depth, result)) {
            result->status = VCF_WIN;
        } else {
            uint64_t rkey = node_key(position, side, 1);
            const DfpnEntry *re = search.table ? &search.table[(rkey >> 6) & DFPN_TABLE_MASK] : NULL;
            if (re && re->epoch == search.epoch && re->key == rkey && (re->flags & 1u) &&
                rules_is_legal(position->rules, &position->board, re->best_move, side)) {
                result->line[0] = re->best_move;
                result->length = 1;
                result->status = VCF_WIN;
            } else {
                result->status = VCF_UNKNOWN;
                result->length = 0;
            }
        }
    } else if (dn == 0 && !search.aborted && !search.incomplete) {
        result->status = VCF_NOT_FOUND;
        result->length = 0;
    } else {
        result->status = VCF_UNKNOWN;
        result->length = 0;
    }
    free(private_table);
}

void vct_search(SearchPosition *position, Stone side, SearchBudget *budget,
                int depth, uint64_t node_cap, uint64_t time_cap_ms, VcfResult *result)
{
    vct_search_impl(position, side, budget, depth, node_cap, time_cap_ms, 0, NULL, result);
}

void vct_search_isolated(SearchPosition *position, Stone side, SearchBudget *budget,
                         int depth, uint64_t node_cap, uint64_t time_cap_ms, VcfResult *result)
{
    vct_search_impl(position, side, budget, depth, node_cap, time_cap_ms, 1, NULL, result);
}

void vct_search_with_table(SearchPosition *position, Stone side, SearchBudget *budget,
                           int depth, uint64_t node_cap, uint64_t time_cap_ms,
                           VctTable *table, VcfResult *result)
{
    vct_search_impl(position, side, budget, depth, node_cap, time_cap_ms, 1, table, result);
}
