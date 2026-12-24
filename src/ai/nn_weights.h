/* 由离线导出工具 training/export.py 自动生成的量化神经网络结构尺寸与权重声明，请勿手动修改数值。 */
#ifndef GOMOKU_NN_WEIGHTS_H
#define GOMOKU_NN_WEIGHTS_H
#include <stdint.h>

/* Mix192-P6-Pol4 网络维度：192 维特征、6 阶段三层估值 MLP、4 阶段 64 通道空间卷积策略头 */
#define NN_DIM 192
#define NN_VAL_IN 384
#define NN_VAL_H1 128
#define NN_VAL_H2 64
#define NN_VAL_PHASES 6
#define NN_POL_PHASES 4
#define NN_SPATIAL_DIM 64
#define NN_PATTERNS 22143

/* 升序排列的规范 9 格线型编号表；nn_F[i] 对应规范型 nn_canon[i] 的特征向量 */
extern const int32_t nn_canon[NN_PATTERNS];
extern const int16_t nn_F[NN_PATTERNS][NN_DIM];
extern const int16_t nn_P[2][NN_PATTERNS];
extern const int8_t nn_WP[2][NN_POL_PHASES][NN_DIM];
extern const int8_t nn_WO[2][NN_POL_PHASES][NN_SPATIAL_DIM];
extern const int8_t nn_WD[2][NN_POL_PHASES][NN_SPATIAL_DIM];
extern const int8_t nn_WK[2][NN_POL_PHASES][NN_SPATIAL_DIM];
extern const int8_t nn_W1[2][NN_VAL_PHASES][NN_VAL_H1][NN_VAL_IN];
extern const int32_t nn_B1[2][NN_VAL_PHASES][NN_VAL_H1];
extern const int8_t nn_W2[2][NN_VAL_PHASES][NN_VAL_H2][NN_VAL_H1];
extern const int32_t nn_B2[2][NN_VAL_PHASES][NN_VAL_H2];
extern const int8_t nn_W3[2][NN_VAL_PHASES][NN_VAL_H2];
extern const int32_t nn_B3[2][NN_VAL_PHASES];

#endif
