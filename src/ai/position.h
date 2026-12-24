/* 搜索增量局面维护接口：管理 Zobrist 哈希、邻域计数、局部胜点缓存与延迟神经网络同步。 */
#ifndef GOMOKU_SEARCH_POSITION_H
#define GOMOKU_SEARCH_POSITION_H
#include "gomoku/ai.h"
#include "nn.h"

/* 延迟神经网络特征更新队列最大长度 */
#define POSITION_NN_PENDING_MAX 256

/* 单步延迟神经网络同步条目：记录格点坐标及变更前后的棋子状态 */
typedef struct {
    Move move;
    unsigned char stone;
    unsigned char prev_stone;
} PositionNnPending;

/* AI 搜索工作区局面结构：封装棋盘副本与各类增量加速缓存 */
typedef struct {
    Board board;
    const RuleSet *rules;
    EvaluationWeights weights;
    int incremental;
    int fast_threats, cache_wins;
    int window_ordering; /* 1 使用五格窗口静态排序，0 退回连续子计数排序 */
    uint64_t hash;
    unsigned short neighbors[GOMOKU_MAX_CELLS];
    unsigned char wins[2][GOMOKU_MAX_CELLS];
    int win_count[2];
    int lines[4][2 * GOMOKU_MAX_SIZE - 1];
    int evaluation;
    SearchResult *stats;
    int use_nn; /* 为 1 时使用内置量化神经网络替代经典估值与走法排序 */
    int nn_pending_count;
    PositionNnPending nn_pending[POSITION_NN_PENDING_MAX];
    NnState nn;
} SearchPosition;

/* 单步落子的撤销记录，用于在搜索回溯时无损恢复增量状态 */
typedef struct {
    Move move;
    Stone side;
    int evaluation, line_scores[4];
    unsigned short win_changes[84];
    unsigned char win_change_count;
} PositionUndo;

/* 计算整个棋盘的 Zobrist 哈希值 */
uint64_t position_full_hash(const Board *board);
/* 结合当前执棋方计算局面置换表键值 */
uint64_t position_key(const SearchPosition *position, Stone side);
/* 以 O(1) 复杂度预计算落子后的局面哈希键，供置换表预取与 DF-PN 查表使用 */
uint64_t position_after_move_key(const SearchPosition *position, Move move, Stone moved_side, Stone next_side);
/* 初始化搜索局面及增量缓存 */
void position_init(SearchPosition *position, const Board *board, const RuleSet *rules,
                   const EvaluationWeights *weights, int incremental, int fast_threats, SearchResult *stats);
/* 在 position_init 后调用，初始化神经网络状态并启用神经网络估值与排序 */
void position_enable_nn(SearchPosition *position);
/* 完整落子与撤销（同步维护哈希、邻域、一步胜点与延迟神经网络队列） */
void position_make(SearchPosition *position, Move move, Stone side, PositionUndo *undo);
void position_unmake(SearchPosition *position, const PositionUndo *undo);
/* 内部轻量 VCF 专用落子/撤销：仅更新棋盘、哈希与胜点计数，跳过神经网络累加器维护；
 * 返回常规搜索前必须严格配对撤销。 */
void position_make_vcf(SearchPosition *position, Move move, Stone side, PositionUndo *undo);
void position_unmake_vcf(SearchPosition *position, const PositionUndo *undo);
/* VCT/VCF 算杀专用快速落子/撤销：同步维护棋盘、哈希、5x5 邻域、胜点与原始线型编码，
 * 跳过高维特征累加器更新；返回常规搜索前必须严格配对撤销。 */
void position_make_vct(SearchPosition *position, Move move, Stone side, PositionUndo *undo);
void position_unmake_vct(SearchPosition *position, const PositionUndo *undo);
/* 收集指定一方当前所有合法的一步胜点，返回数量 */
int position_wins(SearchPosition *position, Stone side, Move *moves);
/* 判断空位是否位于已有棋子的 5x5 邻域内 */
int position_nearby(const SearchPosition *position, Move move);
/* 判断空位是否位于根节点扩展邻域内 */
int position_nearby_wide(const SearchPosition *position, Move move);
/* 计算当前局面从 side 视角的静态评估分（自动触发延迟神经网络同步） */
int position_evaluate(SearchPosition *position, Stone side);
/* 计算空位在常规搜索中的静态候选排序分 */
int position_move_order(SearchPosition *position, Move move, Stone side);
/* 计算空位在 VCT/VCF 算杀中的轻量静态排序分 */
int position_move_order_fast(const SearchPosition *position, Move move, Stone side);
/* 计算某格点沿指定方向所属棋盘直线的索引 */
int position_line_index(const Board *board, Move move, int direction);
#endif
