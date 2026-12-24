/* 量化线型增量神经网络（NNUE）推理接口：
 * 每个交点沿四个方向提取 9 格局部窗口并映射为特征向量，汇总后的累加器输入
 * 分阶段全连接估值头；策略头结合线型先验与 5x5 对称环空间卷积给出候选排序分。
 * 单次落子仅影响至多 33 个交点的局部窗口，全流程使用定点数整型运算。 */
#ifndef GOMOKU_NN_H
#define GOMOKU_NN_H

#include "gomoku/board.h"
#include "nn_weights.h"

/* 神经网络增量推理上下文（64 字节对齐以适配 AVX2 / AVX-VNNI / AVX-512 指令） */
typedef struct {
    int size;
    int move_count;
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
    _Alignas(64) int32_t acc[NN_DIM];
    /* 每格四方向线型特征之和（进入逐点 Clipped-ReLU 激活之前） */
    _Alignas(64) int16_t cell_sum[GOMOKU_MAX_CELLS][NN_DIM];
    /* 每格缓存的 [0..127] Clipped-ReLU 激活值，避免增量更新与空间卷积重复计算激活 */
    _Alignas(64) uint8_t cell_h[GOMOKU_MAX_CELLS][NN_DIM];
#else
    int32_t acc[NN_DIM];
    int16_t cell_sum[GOMOKU_MAX_CELLS][NN_DIM];
    uint8_t cell_h[GOMOKU_MAX_CELLS][NN_DIM];
#endif
    /* 实时棋盘对应的原始 9 格四进制线型编码（每格 4 个方向） */
    int32_t raw[GOMOKU_MAX_CELLS][4];
    /* 与 cell_sum/cell_h/acc 当前一致的线型编码，用于支持延迟特征同步 */
    int32_t feat_raw[GOMOKU_MAX_CELLS][4];
} NnState;

/* 自检：校验运行时线型映射表与内置量化权重表是否完全一致 */
int nn_self_check(void);
/* 根据当前棋盘完整初始化神经网络状态与全部累加器 */
void nn_init(NnState *state, const Board *board);
/* 在落子或提子后立即增量更新原始编码与特征累加器 */
void nn_update(NnState *state, const Board *board, Move move);
/* 轻量增量更新：仅刷新原始线型编码 raw（供 VCT/VCF 使用，跳过高维特征累加器）；
 * 调用结束后须反向配对恢复，方可重新调用 nn_evaluate/nn_policy。 */
void nn_update_raw(NnState *state, const Board *board, Move move);
/* 根据单格棋子变化增量同步 feat_raw、cell_sum、cell_h 与全局 acc */
void nn_update_feat(NnState *state, Move move, int stone);
/* 从 side 视角计算局面估值分，输出限幅在 [-1000000, +1000000] */
int nn_evaluate(const NnState *state, Stone side);
/* 返回缩放前的原始估值头输出，供一致性测试核验 */
int nn_output(const NnState *state, Stone side);

/* 基于空位四方向 9 格窗口预计算的 O(1) 棋型威胁标志位 */
#define NN_FLAG_BLACK_FOUR       (1u << 0)
#define NN_FLAG_BLACK_OPEN_FOUR  (1u << 1)
#define NN_FLAG_BLACK_OPEN_THREE (1u << 2)
#define NN_FLAG_WHITE_FOUR       (1u << 3)
#define NN_FLAG_WHITE_OPEN_FOUR  (1u << 4)
#define NN_FLAG_WHITE_OPEN_THREE (1u << 5)
#define NN_FLAG_BLACK_WIN        (1u << 6)
#define NN_FLAG_WHITE_WIN        (1u << 7)

/* 计算空位的完整策略排序分（含 5x5 对称环空间卷积） */
int nn_policy(const NnState *state, Move move, Stone side);
/* 计算空位的轻量线性策略分（仅 4 次查表，供 VCT/VCF 排序使用） */
int nn_policy_linear(const NnState *state, Move move, Stone side);
/* 以 O(1) 复杂度汇总某空位四个方向的威胁标志位并集 */
unsigned nn_cell_flags(const NnState *state, Move move);
/* 以 O(1) 复杂度判断该空位落子后是否可形成至少两个成五点（活四或双四形态） */
int nn_cell_has_two_four_points(const NnState *state, Move move, Stone side);

#endif
