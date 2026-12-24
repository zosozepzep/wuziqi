/* AI 搜索引擎内部共享接口：定义协作式预算控制与 VCF/VCT 算杀模块调用入口。 */
#ifndef GOMOKU_SEARCH_INTERNAL_H
#define GOMOKU_SEARCH_INTERNAL_H
#include "position.h"

/* 协作式时间与节点预算控制器，供主搜索、辅助线程与算杀模块共用 */
typedef struct {
    const SearchLimits *limits;
    SearchResult *stats;
    uint64_t started;
    uint64_t soft_limit_ms;     /* 非 0 时覆盖 limits->time_limit_ms 作为软时间上限 */
    uint32_t clock_ticks;       /* 定时检查节流计数器，减少高频系统时钟查询开销 */
    volatile int *shared_stop;  /* 多线程共享中止标志，任一线程触发后通知其余线程停搜 */
    int aborted;
    SearchStop stop;
} SearchBudget;

/* 检查是否触发时间、节点或共享中止条件 */
int budget_check(SearchBudget *budget);
/* 计入一个搜索节点并执行预算检查 */
int budget_enter(SearchBudget *budget);

/* 根节点或外部调用的完整连续冲四（VCF）求解器 */
void vcf_search(SearchPosition *position, Stone side, SearchBudget *budget,
                int depth, uint64_t node_cap, uint64_t time_cap_ms, VcfResult *result);
/* 供 Alpha-Beta 内部或叶子节点调用的轻量级快速 VCF（跳过神经网络更新）；
 * 找到确切连续冲四胜线时返回 1，并写出首着与总步数。 */
int vcf_quick_win(SearchPosition *position, Stone side, SearchBudget *budget,
                  int max_depth, int node_cap, Move *out_move, int *out_length);

/* DF-PN 连续威胁算杀（VCT）专用置换表不透明类型 */
typedef struct VctTable VctTable;
VctTable *vct_table_create(void);
void vct_table_destroy(VctTable *table);

/* 使用模块共享表执行冲四加活三的连续威胁算杀（depth 为进攻方最大步数） */
void vct_search(SearchPosition *position, Stone side, SearchBudget *budget,
                int depth, uint64_t node_cap, uint64_t time_cap_ms, VcfResult *result);
/* 线程安全版本：内部临时分配私有 DF-PN 表，适用于多线程环境 */
void vct_search_isolated(SearchPosition *position, Stone side, SearchBudget *budget,
                         int depth, uint64_t node_cap, uint64_t time_cap_ms, VcfResult *result);
/* 线程安全复用版本：复用调用方持有的持久化私有 DF-PN 表，支持 O(1) 代龄清零 */
void vct_search_with_table(SearchPosition *position, Stone side, SearchBudget *budget,
                           int depth, uint64_t node_cap, uint64_t time_cap_ms,
                           VctTable *table, VcfResult *result);
#endif
