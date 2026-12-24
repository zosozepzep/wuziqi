#ifndef GOMOKU_AI_H
#define GOMOKU_AI_H

#include "gomoku/rules.h"
#include "gomoku/evaluate.h"
#include <stdint.h>
#include <stddef.h>

/* 搜索基础常量定义 */
#define AI_MAX_DEPTH 32
#define AI_MATE_SCORE 10000000
#define AI_MAX_VCF_DEPTH 12
#define AI_MAX_PV 72

/* 单调毫秒时钟回调类型，由调用方按平台注入 */
typedef uint64_t (*AIClock)(void *context);

/* 单次 AI 决策的搜索预算与算法开关配置 */
typedef struct {
    int max_depth;              /* 最大迭代加深层数 */
    int max_candidates;         /* 普通候选点上限，0 表示保留全部邻域空位；必防与成四着法不截断 */
    uint64_t time_limit_ms;     /* 协作式时间预算（毫秒），0 表示不限时 */
    uint64_t node_limit;        /* 累计搜索节点上限，0 表示不限节点 */
    AIClock now_ms;             /* 启用时间预算时必须提供的单调时钟回调 */
    void *clock_context;        /* 传递给时钟回调的上下文指针 */
    int tt_mb;                  /* 置换表内存容量（MiB），0 表示关闭缓存 */
    int use_ordering;           /* 在确定候选集后启用 TT/PV/历史启发式排序 */
    int use_incremental;        /* 启用增量局面估值、邻域与局部威胁缓存 */
    int vcf_depth;              /* 根节点连续冲四搜索的最大进攻步数，0 关闭 */
    uint64_t vcf_nodes;         /* VCF 局部节点上限（同时计入总节点预算），0 关闭 */
    int use_fast_threats;       /* 启用快速胜点回调、局部胜点缓存及 VCF 必要条件过滤 */
    int use_window_ordering;    /* 使用五格窗口静态排序（可识别跳四）；0 退回连续子计数 */
    int keep_fours;             /* 保留成四着法，不受 max_candidates 数量截断 */
    /* 当根节点给出必胜级分值时，用对手 VCF 复核是否存在反杀；
     * 若被反驳则排除该着法并重新搜索，独立于 vcf_depth 开关。 */
    int verify_wins;
    /* 启用内置量化线型神经网络（NNUE）替代手工权重进行局面估值与候选排序；
     * 胜负、禁手及必防判断仍完全交由 RuleSet 处理。 */
    int use_nn;
    /* 根节点连续威胁（冲四与活三）算杀开关：先寻找己方强制取胜路线，
     * 并检查拟选着法是否会被对手通过连续威胁强制取胜。 */
    int vct_depth;
    uint64_t vct_nodes;
    /* 现代搜索优化开关：启用 PVS、期望窗口、LMR、持久化共享置换表、
     * 单一应手延伸与保守前向裁剪；置 0 保持旧版固定深度搜索行为一致。 */
    int use_modern_search;
    /* Lazy SMP 并行搜索线程数（0 或 1 为单线程，最高支持 16 线程） */
    int threads;
} SearchLimits;

/* AI 接口返回状态、停止原因与 VCF/VCT 求解状态枚举 */
typedef enum { AI_OK = 0, AI_NO_MOVE, AI_INVALID_ARGUMENT } AIStatus;
typedef enum { AI_STOP_DEPTH = 0, AI_STOP_TIME, AI_STOP_NODES, AI_STOP_TACTIC, AI_STOP_VCF } SearchStop;
typedef enum { VCF_NOT_FOUND = 0, VCF_WIN, VCF_UNKNOWN, VCF_UNSUPPORTED, VCF_DISABLED } VcfStatus;

/* 连续冲四或连续威胁求解结果，包含代表性强制攻防线路 */
typedef struct {
    VcfStatus status;
    Move line[AI_MAX_PV];       /* 完整攻防主线，末尾为取胜一手 */
    int length;
    uint64_t nodes;
} VcfResult;

/* 单次决策的输出结果及各类诊断统计数据 */
typedef struct {
    Move move;                  /* 最终选定的合法落子坐标 */
    int score;                  /* 从当前执棋方视角计算的局面评估分 */
    int completed_depth;        /* 最近完成的迭代深度；0 表示直接战术返回或备选着法 */
    uint64_t nodes;             /* 总搜索节点数 */
    uint64_t elapsed_ms;        /* 实际耗时（毫秒） */
    SearchStop stop;            /* 搜索终止原因 */
    uint64_t tt_probes, tt_hits, tt_cutoffs, beta_cutoffs;
    uint64_t threat_checks, eval_calls, line_updates, generated_moves;
    uint64_t vcf_nodes;
    size_t tt_bytes;
    VcfStatus vcf_status;
    Move pv[AI_MAX_PV];         /* 主变着法序列 */
    int pv_length;
    uint64_t fast_win_checks, vcf_candidates, vcf_filtered, vcf_attack_checks;
    uint64_t kept_fours;        /* 因构成冲四/活四而豁免截断的候选数 */
    int verify_rejections;      /* 本步中被对手 VCF 反驳并排除的根着法次数 */
    uint64_t vct_nodes;
    int vct_rejections;         /* 本步中被对手 VCT 检验排除的根着法次数 */
    int seldepth;               /* 搜索实际到达的最大选择深度 */
} SearchResult;

/* 返回默认的搜索预算配置（默认关闭时间限制，无时钟依赖） */
SearchLimits ai_default_limits(void);
/* 返回停止原因的字符串名称 */
const char *search_stop_name(SearchStop stop);
/* 为当前局面选择最佳合法着法，过程不修改调用方传入的 board；
 * 若局面已结束则返回 AI_NO_MOVE；weights 可传 NULL 以使用默认手工权重。 */
AIStatus ai_choose_move(const Board *board, Stone side, const RuleSet *rules,
                        const SearchLimits *limits, const EvaluationWeights *weights,
                        SearchResult *result);
/* 返回 VCF 求解状态的字符串名称 */
const char *vcf_status_name(VcfStatus status);
/* 单独对当前局面执行连续冲四算杀，不落盘修改棋盘 */
AIStatus ai_find_vcf(const Board *board, Stone side, const RuleSet *rules,
                     const SearchLimits *limits, VcfResult *result);
/* 加载外挂有序二进制开局库（.gbook，文件头标识 "GBK1"）；成功返回 1，失败返回 0 */
int ai_load_opening_book(const char *path);
/* 返回当前已加载外挂开局库的条目数量 */
int ai_opening_book_entries(void);

#endif
