/* Mix192-P6-Pol4 量化线型增量神经网络（NNUE）推理实现：
 * 支持 AVX-512 VNNI、256 位 AVX-VNNI、AVX2 及纯标量四档后端，整型算术与 Python 参考实现逐位一致。 */
#include "nn.h"
#include <string.h>
#if defined(__AVX2__) || (defined(__AVX512BW__) && defined(__AVX512VL__) && defined(__AVX512VNNI__))
#include <immintrin.h>
#endif

#if defined(__AVX512BW__) && defined(__AVX512VL__) && defined(__AVX512VNNI__)
#define NN_USE_AVX512_VNNI 1
#define NN_USE_AVX_VNNI 0
#elif defined(__AVX2__) && defined(__AVXVNNI__)
#define NN_USE_AVX512_VNNI 0
#define NN_USE_AVX_VNNI 1
#else
#define NN_USE_AVX512_VNNI 0
#define NN_USE_AVX_VNNI 0
#endif

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define NN_ALIGN64 _Alignas(64)
#else
#define NN_ALIGN64
#endif

#define NN_SPAN 9
#define NN_HALF 4
#define NN_RAW_COUNT (1 << (2 * NN_SPAN))
#define NN_OFF_BOARD 3
#define NN_SCORE_LIMIT 1000000

/* 编译期静态断言：确保导出权重表尺寸及通道对齐满足向量内核要求 */
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(nn_canon) / sizeof(nn_canon[0]) == NN_PATTERNS, "nn_canon size mismatch");
_Static_assert((NN_DIM % 64) == 0, "NN_DIM must be a multiple of 64");
_Static_assert(NN_VAL_IN == 2 * NN_DIM, "NN_VAL_IN must equal 2 * NN_DIM");
_Static_assert((NN_VAL_H1 % 32) == 0 && (NN_VAL_H2 % 32) == 0, "MLP hidden dims must be multiples of 32");
_Static_assert((NN_SPATIAL_DIM % 32) == 0 && NN_SPATIAL_DIM <= NN_DIM, "NN_SPATIAL_DIM must be a multiple of 32 <= NN_DIM");
#else
typedef char nn_canon_size_check[sizeof(nn_canon) / sizeof(nn_canon[0]) == NN_PATTERNS ? 1 : -1];
#endif

static const int step_row[4] = {0, 1, 1, 1};
static const int step_col[4] = {1, 0, 1, -1};
static const int orth_off[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
static const int diag_off[4][2] = {{-1, -1}, {-1, 1}, {1, -1}, {1, 1}};
static const int knight_off[8][2] = {
    {-2, -1}, {-2, 1}, {-1, -2}, {-1, 2}, {1, -2}, {1, 2}, {2, -1}, {2, 1}
};

/* 原始 9 格四进制编码到规范线型下标（0..22142）的映射表；非法编码记为 -1 */
static int16_t pattern_id[NN_RAW_COUNT];
static unsigned char pattern_flags[NN_PATTERNS];
static int pattern_ready, pattern_distinct, pattern_missing;

static int offset(int row, int col) { return row * GOMOKU_MAX_SIZE + col; }

static int digit(int raw, int index) { return (raw >> (2 * index)) & 3; }

static int mirrored(int raw)
{
    int index, result = 0;
    for (index = 0; index < NN_SPAN; ++index)
        result |= digit(raw, index) << (2 * (NN_SPAN - 1 - index));
    return result;
}

/* 校验 9 格编码是否合法：中心格必须在棋盘内，且越界格只能连续出现在窗口两端 */
static int pattern_valid(int raw)
{
    int index, seen = 0;
    if (digit(raw, NN_HALF) == NN_OFF_BOARD) return 0;
    for (index = 0; index < NN_HALF; ++index) {
        if (digit(raw, index) != NN_OFF_BOARD) seen = 1;
        else if (seen) return 0;
    }
    for (seen = 0, index = NN_SPAN - 1; index > NN_HALF; --index) {
        if (digit(raw, index) != NN_OFF_BOARD) seen = 1;
        else if (seen) return 0;
    }
    return 1;
}

static int canon_rank(int canon)
{
    int low = 0, high = NN_PATTERNS - 1;
    while (low <= high) {
        int middle = (low + high) / 2;
        if (nn_canon[middle] == canon) return middle;
        if (nn_canon[middle] < canon) low = middle + 1;
        else high = middle - 1;
    }
    return -1;
}

static int span_completion_points(const unsigned char cells[NN_SPAN], int side)
{
    unsigned char completes[NN_SPAN] = {0};
    int start, i, count = 0;
    for (start = 0; start <= 4; ++start) {
        int stones = 0, empty = -1;
        for (i = start; i < start + 5; ++i) {
            if (cells[i] == side) ++stones;
            else if (cells[i] == STONE_EMPTY) empty = i;
            else stones = -9;
        }
        if (stones == 4 && empty >= 0) completes[empty] = 1;
    }
    for (i = 0; i < NN_SPAN; ++i) count += completes[i];
    return count;
}

/* 为单条规范 9 格空位线型预计算一步胜、冲四、活四、活三的 O(1) 位标志 */
static unsigned char compute_canon_flags(int canon)
{
    unsigned char cells[NN_SPAN];
    unsigned char flags = 0;
    int i, side;
    if (digit(canon, NN_HALF) != STONE_EMPTY) return 0;
    for (i = 0; i < NN_SPAN; ++i) cells[i] = (unsigned char)digit(canon, i);
    for (side = STONE_BLACK; side <= STONE_WHITE; ++side) {
        int shift = (side == STONE_BLACK) ? 0 : 3;
        int pts, open_three = 0, run_left = 0, run_right = 0;
        for (i = NN_HALF - 1; i >= 0 && cells[i] == side; --i) ++run_left;
        for (i = NN_HALF + 1; i < NN_SPAN && cells[i] == side; ++i) ++run_right;
        if (run_left + run_right >= 4)
            flags |= (unsigned char)(side == STONE_BLACK ? NN_FLAG_BLACK_WIN : NN_FLAG_WHITE_WIN);
        cells[NN_HALF] = (unsigned char)side;
        pts = span_completion_points(cells, side);
        if (pts >= 1) flags |= (unsigned char)(1u << shift);
        if (pts >= 2) flags |= (unsigned char)(2u << shift);
        for (i = 0; i < NN_SPAN && !open_three; ++i) {
            if (cells[i] != STONE_EMPTY) continue;
            cells[i] = (unsigned char)side;
            if (span_completion_points(cells, side) >= 2) open_three = 1;
            cells[i] = STONE_EMPTY;
        }
        if (open_three) flags |= (unsigned char)(4u << shift);
        cells[NN_HALF] = STONE_EMPTY;
    }
    return flags;
}

/* 一次性初始化全部原始编码到规范 ID 的查找表与威胁标志表 */
static void build_patterns(void)
{
    int raw, idx;
    if (pattern_ready) return;
    for (idx = 0; idx < NN_PATTERNS; ++idx)
        pattern_flags[idx] = compute_canon_flags(nn_canon[idx]);
    for (raw = 0; raw < NN_RAW_COUNT; ++raw) {
        int other, rank;
        pattern_id[raw] = -1;
        if (!pattern_valid(raw)) continue;
        other = mirrored(raw);
        rank = canon_rank(raw < other ? raw : other);
        if (rank < 0) { ++pattern_missing; continue; }
        pattern_id[raw] = (int16_t)rank;
        if (raw <= other) ++pattern_distinct;
    }
    pattern_ready = 1;
}

int nn_self_check(void)
{
    int index;
    build_patterns();
    for (index = 1; index < NN_PATTERNS; ++index)
        if (nn_canon[index - 1] >= nn_canon[index]) return 0;
    return !pattern_missing && pattern_distinct == NN_PATTERNS;
}

static int cell_state(const Board *board, int row, int col)
{
    if (row < 0 || col < 0 || row >= board->size || col >= board->size) return NN_OFF_BOARD;
    return (int)board->cells[row][col];
}

/* 逐点 Clipped-ReLU 激活：将 int16 特征和右移 3 位并截断至 [0, 127] */
static int32_t point_relu(int32_t s)
{
    return s <= 0 ? 0 : (s >= 127 * 8 ? 127 : (s >> 3));
}

#if NN_USE_AVX512_VNNI
static inline __m512i relu_epi16_vec512(__m512i s)
{
    const __m512i zero = _mm512_setzero_si512();
    const __m512i vmax = _mm512_set1_epi16(127);
    return _mm512_min_epi16(vmax, _mm512_srai_epi16(_mm512_max_epi16(s, zero), 3));
}

static inline void update_cell_avx512(int16_t * restrict cs, uint8_t * restrict ch,
                                      const int16_t * restrict added,
                                      const int16_t * restrict removed,
                                      int16_t * restrict acc_delta)
{
    int k;
    for (k = 0; k < NN_DIM; k += 32) {
        __m512i v_old = _mm512_loadu_si512((const void *)(cs + k));
        __m512i v_add = _mm512_loadu_si512((const void *)(added + k));
        __m512i v_rem = _mm512_loadu_si512((const void *)(removed + k));
        __m512i v_new = _mm512_add_epi16(v_old, _mm512_sub_epi16(v_add, v_rem));
        __m512i h_new = relu_epi16_vec512(v_new);
        __m512i h_old = _mm512_cvtepu8_epi16(_mm256_loadu_si256((const __m256i *)(ch + k)));
        __m512i v_diff = _mm512_sub_epi16(h_new, h_old);
        _mm512_storeu_si512((void *)(cs + k), v_new);
        _mm256_storeu_si256((__m256i *)(ch + k), _mm512_cvtepi16_epi8(h_new));
        _mm512_storeu_si512((void *)(acc_delta + k),
                            _mm512_add_epi16(_mm512_loadu_si512((const void *)(acc_delta + k)), v_diff));
    }
}

/* 使用 AVX-512 VPDPBUSD 指令计算无符号 [0..127] 激活向量与 int8 权重向量的精确点积 */
static inline int32_t dot_u8_i8_avx512vnni(const int8_t * restrict w, const uint8_t * restrict x, int n)
{
    __m512i acc = _mm512_setzero_si512();
    int k = 0;
    for (; k + 64 <= n; k += 64) {
        __m512i vx = _mm512_loadu_si512((const void *)(x + k));
        __m512i vw = _mm512_loadu_si512((const void *)(w + k));
        acc = _mm512_dpbusd_epi32(acc, vx, vw);
    }
    if (k + 32 <= n) {
        __m256i vx2 = _mm256_loadu_si256((const __m256i *)(x + k));
        __m256i vw2 = _mm256_loadu_si256((const __m256i *)(w + k));
        __m256i acc2 = _mm256_dpbusd_epi32(_mm256_setzero_si256(), vx2, vw2);
        return _mm512_reduce_add_epi32(acc) +
               _mm512_reduce_add_epi32(_mm512_zextsi256_si512(acc2));
    }
    return _mm512_reduce_add_epi32(acc);
}

/* 4 路寄存器分块矩阵向量乘：4 行权重共用输入向量加载，用 4 个独立累加器掩盖指令延迟 */
static inline void matvec4_u8_i8_avx512vnni(const int8_t * restrict w0, const int8_t * restrict w1,
                                            const int8_t * restrict w2, const int8_t * restrict w3,
                                            const uint8_t * restrict x, int n,
                                            const int32_t * restrict bias, uint8_t * restrict out)
{
    __m512i a0 = _mm512_setzero_si512();
    __m512i a1 = _mm512_setzero_si512();
    __m512i a2 = _mm512_setzero_si512();
    __m512i a3 = _mm512_setzero_si512();
    int32_t s0, s1, s2, s3;
    int k = 0;
    for (; k + 64 <= n; k += 64) {
        __m512i vx = _mm512_load_si512((const void *)(x + k));
        a0 = _mm512_dpbusd_epi32(a0, vx, _mm512_loadu_si512((const void *)(w0 + k)));
        a1 = _mm512_dpbusd_epi32(a1, vx, _mm512_loadu_si512((const void *)(w1 + k)));
        a2 = _mm512_dpbusd_epi32(a2, vx, _mm512_loadu_si512((const void *)(w2 + k)));
        a3 = _mm512_dpbusd_epi32(a3, vx, _mm512_loadu_si512((const void *)(w3 + k)));
    }
    s0 = bias[0] + _mm512_reduce_add_epi32(a0);
    s1 = bias[1] + _mm512_reduce_add_epi32(a1);
    s2 = bias[2] + _mm512_reduce_add_epi32(a2);
    s3 = bias[3] + _mm512_reduce_add_epi32(a3);
    if (k + 32 <= n) {
        __m256i vx2 = _mm256_load_si256((const __m256i *)(x + k));
        __m256i z = _mm256_setzero_si256();
        s0 += _mm512_reduce_add_epi32(_mm512_zextsi256_si512(_mm256_dpbusd_epi32(z, vx2, _mm256_loadu_si256((const __m256i *)(w0 + k)))));
        s1 += _mm512_reduce_add_epi32(_mm512_zextsi256_si512(_mm256_dpbusd_epi32(z, vx2, _mm256_loadu_si256((const __m256i *)(w1 + k)))));
        s2 += _mm512_reduce_add_epi32(_mm512_zextsi256_si512(_mm256_dpbusd_epi32(z, vx2, _mm256_loadu_si256((const __m256i *)(w2 + k)))));
        s3 += _mm512_reduce_add_epi32(_mm512_zextsi256_si512(_mm256_dpbusd_epi32(z, vx2, _mm256_loadu_si256((const __m256i *)(w3 + k)))));
    }
    out[0] = (uint8_t)(s0 <= 0 ? 0 : (s0 >= 127 * 64 ? 127 : (s0 >> 6)));
    out[1] = (uint8_t)(s1 <= 0 ? 0 : (s1 >= 127 * 64 ? 127 : (s1 >> 6)));
    out[2] = (uint8_t)(s2 <= 0 ? 0 : (s2 >= 127 * 64 ? 127 : (s2 >> 6)));
    out[3] = (uint8_t)(s3 <= 0 ? 0 : (s3 >= 127 * 64 ? 127 : (s3 >> 6)));
}
#elif defined(__AVX2__)
static inline int32_t hsum_epi32(__m256i v)
{
    __m128i vlow = _mm256_castsi256_si128(v);
    __m128i vhigh = _mm256_extracti128_si256(v, 1);
    __m128i sum = _mm_add_epi32(vlow, vhigh);
    __m128i shuf = _mm_shuffle_epi32(sum, 0x4E);
    sum = _mm_add_epi32(sum, shuf);
    shuf = _mm_shuffle_epi32(sum, 0xB1);
    sum = _mm_add_epi32(sum, shuf);
    return _mm_cvtsi128_si32(sum);
}

static inline __m256i relu_epi16_vec(__m256i s)
{
    const __m256i zero = _mm256_setzero_si256();
    const __m256i vmax = _mm256_set1_epi16(127);
    return _mm256_min_epi16(vmax, _mm256_srai_epi16(_mm256_max_epi16(s, zero), 3));
}

static inline void update_cell_avx2(int16_t * restrict cs, uint8_t * restrict ch,
                                    const int16_t * restrict added,
                                    const int16_t * restrict removed,
                                    int16_t * restrict acc_delta)
{
    int k;
    for (k = 0; k < NN_DIM; k += 16) {
        __m256i v_old = _mm256_loadu_si256((const __m256i *)(cs + k));
        __m256i v_add = _mm256_loadu_si256((const __m256i *)(added + k));
        __m256i v_rem = _mm256_loadu_si256((const __m256i *)(removed + k));
        __m256i v_new = _mm256_add_epi16(v_old, _mm256_sub_epi16(v_add, v_rem));
        __m256i h_new = relu_epi16_vec(v_new);
        __m256i h_old = _mm256_cvtepu8_epi16(_mm_loadu_si128((const __m128i *)(ch + k)));
        __m256i v_diff = _mm256_sub_epi16(h_new, h_old);
        __m128i h_packed = _mm_packus_epi16(_mm256_castsi256_si128(h_new),
                                            _mm256_extracti128_si256(h_new, 1));
        _mm256_storeu_si256((__m256i *)(cs + k), v_new);
        _mm_storeu_si128((__m128i *)(ch + k), h_packed);
        _mm256_storeu_si256((__m256i *)(acc_delta + k),
                            _mm256_add_epi16(_mm256_loadu_si256((const __m256i *)(acc_delta + k)), v_diff));
    }
}

#if NN_USE_AVX_VNNI
/* 256 位 VEX AVX-VNNI VPDPBUSD 精确点积（适配 Intel 12-14 代 / Core Ultra 等平台） */
static inline int32_t dot_u8_i8_avxvnni(const int8_t * restrict w, const uint8_t * restrict x, int n)
{
    __m256i acc = _mm256_setzero_si256();
    int k;
    for (k = 0; k < n; k += 32) {
        __m256i vx = _mm256_loadu_si256((const __m256i *)(x + k));
        __m256i vw = _mm256_loadu_si256((const __m256i *)(w + k));
        acc = _mm256_dpbusd_epi32(acc, vx, vw);
    }
    return hsum_epi32(acc);
}

static inline void matvec4_u8_i8_avxvnni(const int8_t * restrict w0, const int8_t * restrict w1,
                                         const int8_t * restrict w2, const int8_t * restrict w3,
                                         const uint8_t * restrict x, int n,
                                         const int32_t * restrict bias, uint8_t * restrict out)
{
    __m256i a0 = _mm256_setzero_si256();
    __m256i a1 = _mm256_setzero_si256();
    __m256i a2 = _mm256_setzero_si256();
    __m256i a3 = _mm256_setzero_si256();
    int32_t s0, s1, s2, s3;
    int k;
    for (k = 0; k < n; k += 32) {
        __m256i vx = _mm256_load_si256((const __m256i *)(x + k));
        a0 = _mm256_dpbusd_epi32(a0, vx, _mm256_loadu_si256((const __m256i *)(w0 + k)));
        a1 = _mm256_dpbusd_epi32(a1, vx, _mm256_loadu_si256((const __m256i *)(w1 + k)));
        a2 = _mm256_dpbusd_epi32(a2, vx, _mm256_loadu_si256((const __m256i *)(w2 + k)));
        a3 = _mm256_dpbusd_epi32(a3, vx, _mm256_loadu_si256((const __m256i *)(w3 + k)));
    }
    s0 = bias[0] + hsum_epi32(a0);
    s1 = bias[1] + hsum_epi32(a1);
    s2 = bias[2] + hsum_epi32(a2);
    s3 = bias[3] + hsum_epi32(a3);
    out[0] = (uint8_t)(s0 <= 0 ? 0 : (s0 >= 127 * 64 ? 127 : (s0 >> 6)));
    out[1] = (uint8_t)(s1 <= 0 ? 0 : (s1 >= 127 * 64 ? 127 : (s1 >> 6)));
    out[2] = (uint8_t)(s2 <= 0 ? 0 : (s2 >= 127 * 64 ? 127 : (s2 >> 6)));
    out[3] = (uint8_t)(s3 <= 0 ? 0 : (s3 >= 127 * 64 ? 127 : (s3 >> 6)));
}
#else
static inline int32_t dot_i8_i16_avx2(const int8_t * restrict w, const int16_t * restrict x, int n)
{
    __m256i acc = _mm256_setzero_si256();
    int k;
    for (k = 0; k < n; k += 16) {
        __m256i vw = _mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i *)(w + k)));
        __m256i vx = _mm256_loadu_si256((const __m256i *)(x + k));
        acc = _mm256_add_epi32(acc, _mm256_madd_epi16(vw, vx));
    }
    return hsum_epi32(acc);
}

static inline void matvec4_i8_i16_avx2(const int8_t * restrict w0, const int8_t * restrict w1,
                                       const int8_t * restrict w2, const int8_t * restrict w3,
                                       const int16_t * restrict x, int n,
                                       const int32_t * restrict bias, int16_t * restrict out)
{
    __m256i a0 = _mm256_setzero_si256();
    __m256i a1 = _mm256_setzero_si256();
    __m256i a2 = _mm256_setzero_si256();
    __m256i a3 = _mm256_setzero_si256();
    int32_t s0, s1, s2, s3;
    int k;
    for (k = 0; k < n; k += 16) {
        __m256i vx = _mm256_load_si256((const __m256i *)(x + k));
        a0 = _mm256_add_epi32(a0, _mm256_madd_epi16(_mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i *)(w0 + k))), vx));
        a1 = _mm256_add_epi32(a1, _mm256_madd_epi16(_mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i *)(w1 + k))), vx));
        a2 = _mm256_add_epi32(a2, _mm256_madd_epi16(_mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i *)(w2 + k))), vx));
        a3 = _mm256_add_epi32(a3, _mm256_madd_epi16(_mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i *)(w3 + k))), vx));
    }
    s0 = bias[0] + hsum_epi32(a0);
    s1 = bias[1] + hsum_epi32(a1);
    s2 = bias[2] + hsum_epi32(a2);
    s3 = bias[3] + hsum_epi32(a3);
    out[0] = (int16_t)(s0 <= 0 ? 0 : (s0 >= 127 * 64 ? 127 : (s0 >> 6)));
    out[1] = (int16_t)(s1 <= 0 ? 0 : (s1 >= 127 * 64 ? 127 : (s1 >> 6)));
    out[2] = (int16_t)(s2 <= 0 ? 0 : (s2 >= 127 * 64 ? 127 : (s2 >> 6)));
    out[3] = (int16_t)(s3 <= 0 ? 0 : (s3 >= 127 * 64 ? 127 : (s3 >> 6)));
}
#endif
#endif

void nn_init(NnState *state, const Board *board)
{
    int row, col, direction, index, k;
    int size = board->size;
    build_patterns();
    state->size = size;
    state->move_count = board->move_count;
    for (k = 0; k < NN_DIM; ++k) state->acc[k] = 0;
    for (row = 0; row < size; ++row)
        for (col = 0; col < size; ++col) {
            int idx = offset(row, col);
            int16_t * restrict cs = state->cell_sum[idx];
            int32_t sum[NN_DIM];
            for (k = 0; k < NN_DIM; ++k) sum[k] = 0;
            for (direction = 0; direction < 4; ++direction) {
                const int16_t * restrict feature;
                int raw = 0;
                for (index = 0; index < NN_SPAN; ++index)
                    raw |= cell_state(board, row + (index - NN_HALF) * step_row[direction],
                                      col + (index - NN_HALF) * step_col[direction]) << (2 * index);
                state->raw[idx][direction] = raw;
                state->feat_raw[idx][direction] = raw;
                feature = nn_F[pattern_id[raw]];
                for (k = 0; k < NN_DIM; ++k) sum[k] += (int32_t)feature[k];
            }
            for (k = 0; k < NN_DIM; ++k) {
                int32_t h = point_relu(sum[k]);
                cs[k] = (int16_t)sum[k];
                state->cell_h[idx][k] = (uint8_t)h;
                state->acc[k] += h;
            }
        }
}

/* 单步棋子变更的增量特征更新：沿 4 方向最多更新 33 个受影响交点并合并回全局累加器 */
void nn_update_feat(NnState *state, Move move, int stone)
{
    int direction, k, size = state->size;
    int center_idx = offset(move.row, move.col);
    /* 至多 33 格的激活变化量绝对值之和不超过 33 * 127 = 4191，可在 int16 向量寄存器内无溢出合并 */
    NN_ALIGN64 int16_t acc_delta[NN_DIM];
    NN_ALIGN64 int32_t center_delta[NN_DIM];
    int center_changed = 0;
    memset(acc_delta, 0, sizeof(acc_delta));
    memset(center_delta, 0, sizeof(center_delta));
    for (direction = 0; direction < 4; ++direction) {
        int dr = step_row[direction], dc = step_col[direction];
        int row = move.row - NN_HALF * dr;
        int col = move.col - NN_HALF * dc;
        int shift = 2 * (NN_SPAN - 1);
        int step;
        for (step = 0; step < NN_SPAN; ++step, row += dr, col += dc, shift -= 2) {
            int idx, before, after;
            const int16_t * restrict removed;
            const int16_t * restrict added;
            int32_t *slot;
            if (row < 0 || col < 0 || row >= size || col >= size) continue;
            idx = offset(row, col);
            slot = &state->feat_raw[idx][direction];
            before = *slot;
            after = (before & ~(3 << shift)) | (stone << shift);
            if (after == before) continue;
            *slot = after;
            removed = nn_F[pattern_id[before]];
            added = nn_F[pattern_id[after]];
            if (step == NN_HALF) {
                center_changed = 1;
#if NN_USE_AVX512_VNNI
                for (k = 0; k < NN_DIM; k += 16) {
                    __m512i va = _mm512_cvtepi16_epi32(_mm256_loadu_si256((const __m256i *)(added + k)));
                    __m512i vr = _mm512_cvtepi16_epi32(_mm256_loadu_si256((const __m256i *)(removed + k)));
                    __m512i vc = _mm512_load_si512((const void *)(center_delta + k));
                    _mm512_store_si512((void *)(center_delta + k), _mm512_add_epi32(vc, _mm512_sub_epi32(va, vr)));
                }
#elif defined(__AVX2__)
                for (k = 0; k < NN_DIM; k += 8) {
                    __m256i va = _mm256_cvtepi16_epi32(_mm_loadu_si128((const __m128i *)(added + k)));
                    __m256i vr = _mm256_cvtepi16_epi32(_mm_loadu_si128((const __m128i *)(removed + k)));
                    __m256i vc = _mm256_load_si256((const __m256i *)(center_delta + k));
                    _mm256_store_si256((__m256i *)(center_delta + k), _mm256_add_epi32(vc, _mm256_sub_epi32(va, vr)));
                }
#else
                for (k = 0; k < NN_DIM; ++k)
                    center_delta[k] += (int32_t)added[k] - (int32_t)removed[k];
#endif
            } else {
#if NN_USE_AVX512_VNNI
                update_cell_avx512(state->cell_sum[idx], state->cell_h[idx], added, removed, acc_delta);
#elif defined(__AVX2__)
                update_cell_avx2(state->cell_sum[idx], state->cell_h[idx], added, removed, acc_delta);
#else
                int16_t * restrict cs = state->cell_sum[idx];
                uint8_t * restrict ch = state->cell_h[idx];
                for (k = 0; k < NN_DIM; ++k) {
                    int32_t new_s = (int32_t)cs[k] + (int32_t)added[k] - (int32_t)removed[k];
                    int32_t h_new = point_relu(new_s);
                    int32_t h_old = (int32_t)ch[k];
                    cs[k] = (int16_t)new_s;
                    ch[k] = (uint8_t)h_new;
                    acc_delta[k] = (int16_t)(acc_delta[k] + (h_new - h_old));
                }
#endif
            }
        }
    }
    if (center_changed) {
        int16_t * restrict cs = state->cell_sum[center_idx];
        uint8_t * restrict ch = state->cell_h[center_idx];
        for (k = 0; k < NN_DIM; ++k) {
            int32_t new_s = (int32_t)cs[k] + center_delta[k];
            int32_t h_new = point_relu(new_s);
            int32_t h_old = (int32_t)ch[k];
            cs[k] = (int16_t)new_s;
            ch[k] = (uint8_t)h_new;
            acc_delta[k] = (int16_t)(acc_delta[k] + (h_new - h_old));
        }
    }
#if NN_USE_AVX512_VNNI
    for (k = 0; k < NN_DIM; k += 32) {
        __m512i vd = _mm512_load_si512((const void *)(acc_delta + k));
        __m512i lo = _mm512_cvtepi16_epi32(_mm512_castsi512_si256(vd));
        __m512i hi = _mm512_cvtepi16_epi32(_mm512_extracti64x4_epi64(vd, 1));
        _mm512_storeu_si512((void *)(state->acc + k),
                            _mm512_add_epi32(_mm512_loadu_si512((const void *)(state->acc + k)), lo));
        _mm512_storeu_si512((void *)(state->acc + k + 16),
                            _mm512_add_epi32(_mm512_loadu_si512((const void *)(state->acc + k + 16)), hi));
    }
#elif defined(__AVX2__)
    for (k = 0; k < NN_DIM; k += 16) {
        __m256i vd = _mm256_load_si256((const __m256i *)(acc_delta + k));
        __m256i lo = _mm256_cvtepi16_epi32(_mm256_castsi256_si128(vd));
        __m256i hi = _mm256_cvtepi16_epi32(_mm256_extracti128_si256(vd, 1));
        _mm256_storeu_si256((__m256i *)(state->acc + k),
                            _mm256_add_epi32(_mm256_loadu_si256((const __m256i *)(state->acc + k)), lo));
        _mm256_storeu_si256((__m256i *)(state->acc + k + 8),
                            _mm256_add_epi32(_mm256_loadu_si256((const __m256i *)(state->acc + k + 8)), hi));
    }
#else
    for (k = 0; k < NN_DIM; ++k) state->acc[k] += (int32_t)acc_delta[k];
#endif
}

/* 完整更新单个落点的原始编码与特征累加器 */
void nn_update(NnState *state, const Board *board, Move move)
{
    nn_update_raw(state, board, move);
    nn_update_feat(state, move, (int)board->cells[move.row][move.col]);
}

/* 仅更新受影响 9 格窗口的原始四进制编码（供 VCT/VCF 快速更新及延迟同步模式使用） */
void nn_update_raw(NnState *state, const Board *board, Move move)
{
    int direction, size = board->size;
    int stone = (int)board->cells[move.row][move.col];
    for (direction = 0; direction < 4; ++direction) {
        int dr = step_row[direction], dc = step_col[direction];
        int row = move.row - NN_HALF * dr;
        int col = move.col - NN_HALF * dc;
        int shift = 2 * (NN_SPAN - 1);
        int step;
        for (step = 0; step < NN_SPAN; ++step, row += dr, col += dc, shift -= 2) {
            int32_t *slot;
            if (row < 0 || col < 0 || row >= size || col >= size) continue;
            slot = &state->raw[offset(row, col)][direction];
            *slot = (*slot & ~(3 << shift)) | (stone << shift);
        }
    }
    state->move_count = board->move_count;
}

/* 按棋局已走手数查表选择 6 阶段估值头索引（将开局、中盘与后盘满盘特征分阶段建模） */
#if NN_VAL_PHASES == 6
static int value_phase(int move_count)
{
    if (move_count <= 12) return 0;
    if (move_count <= 22) return 1;
    if (move_count <= 34) return 2;
    if (move_count <= 48) return 3;
    if (move_count <= 68) return 4;
    return 5;
}
#else
static int value_phase(int move_count)
{
    if (move_count <= 16) return 0;
    if (move_count <= 32) return 1;
    if (move_count <= 56) return 2;
    return 3;
}
#endif

/* 按手数查表选择 4 阶段策略头索引 */
#if defined(NN_POL_PHASES) && NN_POL_PHASES == 4
static int policy_phase(int move_count)
{
    if (move_count <= 16) return 0;
    if (move_count <= 32) return 1;
    if (move_count <= 56) return 2;
    return 3;
}
#endif

/* 估值头前向传播：将 192 维累加器经双尺度缩放拼为 384 维输入，依次通过 384->128->64->1 三层 MLP */
int nn_output(const NnState *state, Stone side)
{
#if NN_USE_AVX512_VNNI || NN_USE_AVX_VNNI
    NN_ALIGN64 uint8_t x0[NN_VAL_IN];
    NN_ALIGN64 uint8_t x1[NN_VAL_H1];
    NN_ALIGN64 uint8_t x2[NN_VAL_H2];
#else
    NN_ALIGN64 int16_t x0[NN_VAL_IN];
    NN_ALIGN64 int16_t x1[NN_VAL_H1];
    NN_ALIGN64 int16_t x2[NN_VAL_H2];
#endif
    int32_t out;
    int j, k, s = side == STONE_WHITE;
    int p = value_phase(state->move_count);
#if NN_USE_AVX512_VNNI
    {
        const __m512i z = _mm512_setzero_si512();
        const __m512i vmax = _mm512_set1_epi32(127);
        for (k = 0; k < NN_DIM; k += 16) {
            __m512i v = _mm512_max_epi32(_mm512_loadu_si512((const void *)(state->acc + k)), z);
            __m512i lo = _mm512_min_epi32(_mm512_srai_epi32(v, 4), vmax);
            __m512i hi = _mm512_min_epi32(_mm512_srai_epi32(v, 8), vmax);
            _mm_storeu_si128((__m128i *)(x0 + k), _mm512_cvtepi32_epi8(lo));
            _mm_storeu_si128((__m128i *)(x0 + NN_DIM + k), _mm512_cvtepi32_epi8(hi));
        }
    }
    for (j = 0; j < NN_VAL_H1; j += 4) {
        matvec4_u8_i8_avx512vnni(nn_W1[s][p][j], nn_W1[s][p][j + 1],
                                 nn_W1[s][p][j + 2], nn_W1[s][p][j + 3],
                                 x0, NN_VAL_IN, &nn_B1[s][p][j], &x1[j]);
    }
    for (j = 0; j < NN_VAL_H2; j += 4) {
        matvec4_u8_i8_avx512vnni(nn_W2[s][p][j], nn_W2[s][p][j + 1],
                                 nn_W2[s][p][j + 2], nn_W2[s][p][j + 3],
                                 x1, NN_VAL_H1, &nn_B2[s][p][j], &x2[j]);
    }
    out = nn_B3[s][p] + dot_u8_i8_avx512vnni(nn_W3[s][p], x2, NN_VAL_H2);
#elif NN_USE_AVX_VNNI
    for (k = 0; k < NN_DIM; ++k) {
        int32_t value = state->acc[k];
        x0[k] = (uint8_t)(value <= 0 ? 0 : (value >= 127 * 16 ? 127 : (value >> 4)));
        x0[NN_DIM + k] = (uint8_t)(value <= 0 ? 0 : (value >= 127 * 256 ? 127 : (value >> 8)));
    }
    for (j = 0; j < NN_VAL_H1; j += 4) {
        matvec4_u8_i8_avxvnni(nn_W1[s][p][j], nn_W1[s][p][j + 1],
                              nn_W1[s][p][j + 2], nn_W1[s][p][j + 3],
                              x0, NN_VAL_IN, &nn_B1[s][p][j], &x1[j]);
    }
    for (j = 0; j < NN_VAL_H2; j += 4) {
        matvec4_u8_i8_avxvnni(nn_W2[s][p][j], nn_W2[s][p][j + 1],
                              nn_W2[s][p][j + 2], nn_W2[s][p][j + 3],
                              x1, NN_VAL_H1, &nn_B2[s][p][j], &x2[j]);
    }
    out = nn_B3[s][p] + dot_u8_i8_avxvnni(nn_W3[s][p], x2, NN_VAL_H2);
#elif defined(__AVX2__)
    for (k = 0; k < NN_DIM; ++k) {
        int32_t value = state->acc[k];
        x0[k] = (int16_t)(value <= 0 ? 0 : (value >= 127 * 16 ? 127 : (value >> 4)));
        x0[NN_DIM + k] = (int16_t)(value <= 0 ? 0 : (value >= 127 * 256 ? 127 : (value >> 8)));
    }
    for (j = 0; j < NN_VAL_H1; j += 4) {
        matvec4_i8_i16_avx2(nn_W1[s][p][j], nn_W1[s][p][j + 1],
                            nn_W1[s][p][j + 2], nn_W1[s][p][j + 3],
                            x0, NN_VAL_IN, &nn_B1[s][p][j], &x1[j]);
    }
    for (j = 0; j < NN_VAL_H2; j += 4) {
        matvec4_i8_i16_avx2(nn_W2[s][p][j], nn_W2[s][p][j + 1],
                            nn_W2[s][p][j + 2], nn_W2[s][p][j + 3],
                            x1, NN_VAL_H1, &nn_B2[s][p][j], &x2[j]);
    }
    out = nn_B3[s][p] + dot_i8_i16_avx2(nn_W3[s][p], x2, NN_VAL_H2);
#else
    for (k = 0; k < NN_DIM; ++k) {
        int32_t value = state->acc[k];
        x0[k] = (int16_t)(value <= 0 ? 0 : (value >= 127 * 16 ? 127 : (value >> 4)));
        x0[NN_DIM + k] = (int16_t)(value <= 0 ? 0 : (value >= 127 * 256 ? 127 : (value >> 8)));
    }
    for (j = 0; j < NN_VAL_H1; ++j) {
        int32_t total = nn_B1[s][p][j];
        const int8_t * restrict row = nn_W1[s][p][j];
        for (k = 0; k < NN_VAL_IN; ++k) total += (int32_t)row[k] * (int32_t)x0[k];
        x1[j] = (int16_t)(total <= 0 ? 0 : (total >= 127 * 64 ? 127 : (total >> 6)));
    }
    for (j = 0; j < NN_VAL_H2; ++j) {
        int32_t total = nn_B2[s][p][j];
        const int8_t * restrict row = nn_W2[s][p][j];
        for (k = 0; k < NN_VAL_H1; ++k) total += (int32_t)row[k] * (int32_t)x1[k];
        x2[j] = (int16_t)(total <= 0 ? 0 : (total >= 127 * 64 ? 127 : (total >> 6)));
    }
    out = nn_B3[s][p];
    for (k = 0; k < NN_VAL_H2; ++k) out += (int32_t)nn_W3[s][p][k] * (int32_t)x2[k];
#endif
    return (int)out;
}

int nn_evaluate(const NnState *state, Stone side)
{
    int score = nn_output(state, side) / 8;
    return score > NN_SCORE_LIMIT ? NN_SCORE_LIMIT : score < -NN_SCORE_LIMIT ? -NN_SCORE_LIMIT : score;
}

#if NN_USE_AVX512_VNNI
#if NN_SPATIAL_DIM == 64
static inline __m512i ring_acc_avx512(__m512i acc, const NnState *state, Move move,
                                      const int (*offs)[2], int count,
                                      const int8_t * restrict weight)
{
    int size = state->size;
    int i;
    __m512i w64 = _mm512_loadu_si512((const void *)weight);
    for (i = 0; i < count; ++i) {
        int r = move.row + offs[i][0];
        int c = move.col + offs[i][1];
        if ((unsigned)r < (unsigned)size && (unsigned)c < (unsigned)size) {
            __m512i h64 = _mm512_loadu_si512((const void *)state->cell_h[offset(r, c)]);
            acc = _mm512_dpbusd_epi32(acc, h64, w64);
        }
    }
    return acc;
}
#else
static inline __m256i ring_acc_avx512_32(__m256i acc, const NnState *state, Move move,
                                         const int (*offs)[2], int count,
                                         const int8_t * restrict weight)
{
    int size = state->size;
    int i;
    __m256i w32 = _mm256_loadu_si256((const __m256i *)weight);
    for (i = 0; i < count; ++i) {
        int r = move.row + offs[i][0];
        int c = move.col + offs[i][1];
        if ((unsigned)r < (unsigned)size && (unsigned)c < (unsigned)size) {
            __m256i h32 = _mm256_loadu_si256((const __m256i *)state->cell_h[offset(r, c)]);
            acc = _mm256_dpbusd_epi32(acc, h32, w32);
        }
    }
    return acc;
}
#endif
#elif NN_USE_AVX_VNNI
static inline __m256i ring_acc_avxvnni(__m256i acc, const NnState *state, Move move,
                                       const int (*offs)[2], int count,
                                       const int8_t * restrict weight)
{
    int size = state->size;
    int i;
#if NN_SPATIAL_DIM == 64
    __m256i w0 = _mm256_loadu_si256((const __m256i *)weight);
    __m256i w1 = _mm256_loadu_si256((const __m256i *)(weight + 32));
    for (i = 0; i < count; ++i) {
        int r = move.row + offs[i][0];
        int c = move.col + offs[i][1];
        if ((unsigned)r < (unsigned)size && (unsigned)c < (unsigned)size) {
            const uint8_t *ch = state->cell_h[offset(r, c)];
            acc = _mm256_dpbusd_epi32(acc, _mm256_loadu_si256((const __m256i *)ch), w0);
            acc = _mm256_dpbusd_epi32(acc, _mm256_loadu_si256((const __m256i *)(ch + 32)), w1);
        }
    }
#else
    __m256i w0 = _mm256_loadu_si256((const __m256i *)weight);
    for (i = 0; i < count; ++i) {
        int r = move.row + offs[i][0];
        int c = move.col + offs[i][1];
        if ((unsigned)r < (unsigned)size && (unsigned)c < (unsigned)size) {
            const uint8_t *ch = state->cell_h[offset(r, c)];
            acc = _mm256_dpbusd_epi32(acc, _mm256_loadu_si256((const __m256i *)ch), w0);
        }
    }
#endif
    return acc;
}
#elif defined(__AVX2__)
static inline int32_t ring_dot_avx2(const NnState *state, Move move, const int (*offs)[2], int count,
                                    const int8_t * restrict weight)
{
    int size = state->size;
    int i;
#if NN_SPATIAL_DIM == 64
    __m256i sum0 = _mm256_setzero_si256();
    __m256i sum1 = _mm256_setzero_si256();
    __m256i sum2 = _mm256_setzero_si256();
    __m256i sum3 = _mm256_setzero_si256();
    for (i = 0; i < count; ++i) {
        int r = move.row + offs[i][0];
        int c = move.col + offs[i][1];
        if ((unsigned)r < (unsigned)size && (unsigned)c < (unsigned)size) {
            const uint8_t *ch = state->cell_h[offset(r, c)];
            sum0 = _mm256_add_epi16(sum0, _mm256_cvtepu8_epi16(_mm_loadu_si128((const __m128i *)ch)));
            sum1 = _mm256_add_epi16(sum1, _mm256_cvtepu8_epi16(_mm_loadu_si128((const __m128i *)(ch + 16))));
            sum2 = _mm256_add_epi16(sum2, _mm256_cvtepu8_epi16(_mm_loadu_si128((const __m128i *)(ch + 32))));
            sum3 = _mm256_add_epi16(sum3, _mm256_cvtepu8_epi16(_mm_loadu_si128((const __m128i *)(ch + 48))));
        }
    }
    {
        __m256i w0 = _mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i *)weight));
        __m256i w1 = _mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i *)(weight + 16)));
        __m256i w2 = _mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i *)(weight + 32)));
        __m256i w3 = _mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i *)(weight + 48)));
        __m256i acc0 = _mm256_add_epi32(_mm256_madd_epi16(w0, sum0), _mm256_madd_epi16(w1, sum1));
        __m256i acc1 = _mm256_add_epi32(_mm256_madd_epi16(w2, sum2), _mm256_madd_epi16(w3, sum3));
        return hsum_epi32(_mm256_add_epi32(acc0, acc1));
    }
#else
    __m256i sum0 = _mm256_setzero_si256();
    __m256i sum1 = _mm256_setzero_si256();
    for (i = 0; i < count; ++i) {
        int r = move.row + offs[i][0];
        int c = move.col + offs[i][1];
        if ((unsigned)r < (unsigned)size && (unsigned)c < (unsigned)size) {
            const uint8_t *ch = state->cell_h[offset(r, c)];
            sum0 = _mm256_add_epi16(sum0, _mm256_cvtepu8_epi16(_mm_loadu_si128((const __m128i *)ch)));
            sum1 = _mm256_add_epi16(sum1, _mm256_cvtepu8_epi16(_mm_loadu_si128((const __m128i *)(ch + 16))));
        }
    }
    {
        __m256i w0 = _mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i *)weight));
        __m256i w1 = _mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i *)(weight + 16)));
        __m256i acc = _mm256_add_epi32(_mm256_madd_epi16(w0, sum0), _mm256_madd_epi16(w1, sum1));
        return hsum_epi32(acc);
    }
#endif
}
#else
static int32_t ring_dot_scalar(const NnState *state, Move move, const int (*offs)[2], int count,
                               const int8_t * restrict weight)
{
    int size = state->size;
    int32_t sum[NN_SPATIAL_DIM] = {0};
    int32_t total = 0;
    int i, k;
    for (i = 0; i < count; ++i) {
        int r = move.row + offs[i][0];
        int c = move.col + offs[i][1];
        if ((unsigned)r < (unsigned)size && (unsigned)c < (unsigned)size) {
            const uint8_t *ch = state->cell_h[offset(r, c)];
            for (k = 0; k < NN_SPATIAL_DIM; ++k) sum[k] += (int32_t)ch[k];
        }
    }
    for (k = 0; k < NN_SPATIAL_DIM; ++k) total += (int32_t)weight[k] * sum[k];
    return total;
}
#endif

/* 策略头前向推理：汇总 4 方向线型先验与中心及 5x5 正交/斜向/马步对称环空间卷积输出 */
int nn_policy(const NnState *state, Move move, Stone side)
{
    int idx = offset(move.row, move.col);
    int s = side == STONE_WHITE;
    const int32_t *raw = state->raw[idx];
    const int16_t *table = nn_P[s];
    const uint8_t * restrict ch = state->cell_h[idx];
#if defined(NN_POL_PHASES) && NN_POL_PHASES == 4
    int pp = policy_phase(state->move_count);
    const int8_t * restrict wp = nn_WP[s][pp];
    const int8_t * restrict wo = nn_WO[s][pp];
    const int8_t * restrict wd = nn_WD[s][pp];
    const int8_t * restrict wk = nn_WK[s][pp];
#else
    const int8_t * restrict wp = nn_WP[s];
    const int8_t * restrict wo = nn_WO[s];
    const int8_t * restrict wd = nn_WD[s];
    const int8_t * restrict wk = nn_WK[s];
#endif
    int32_t lin = (int32_t)table[pattern_id[raw[0]]] + (int32_t)table[pattern_id[raw[1]]] +
                  (int32_t)table[pattern_id[raw[2]]] + (int32_t)table[pattern_id[raw[3]]];
    int32_t nl = 0;
#if NN_USE_AVX512_VNNI
    {
        __m512i acc = _mm512_setzero_si512();
        int k;
        for (k = 0; k < NN_DIM; k += 64) {
            __m512i h64 = _mm512_loadu_si512((const void *)(ch + k));
            __m512i w64 = _mm512_loadu_si512((const void *)(wp + k));
            acc = _mm512_dpbusd_epi32(acc, h64, w64);
        }
#if NN_SPATIAL_DIM == 64
        acc = ring_acc_avx512(acc, state, move, orth_off, 4, wo);
        acc = ring_acc_avx512(acc, state, move, diag_off, 4, wd);
        acc = ring_acc_avx512(acc, state, move, knight_off, 8, wk);
        nl = _mm512_reduce_add_epi32(acc);
#else
        {
            __m256i acc_sp = _mm256_setzero_si256();
            acc_sp = ring_acc_avx512_32(acc_sp, state, move, orth_off, 4, wo);
            acc_sp = ring_acc_avx512_32(acc_sp, state, move, diag_off, 4, wd);
            acc_sp = ring_acc_avx512_32(acc_sp, state, move, knight_off, 8, wk);
            nl = _mm512_reduce_add_epi32(acc) +
                 _mm512_reduce_add_epi32(_mm512_zextsi256_si512(acc_sp));
        }
#endif
    }
#elif NN_USE_AVX_VNNI
    {
        __m256i acc = _mm256_setzero_si256();
        int k;
        for (k = 0; k < NN_DIM; k += 32) {
            __m256i h32 = _mm256_loadu_si256((const __m256i *)(ch + k));
            __m256i w32 = _mm256_loadu_si256((const __m256i *)(wp + k));
            acc = _mm256_dpbusd_epi32(acc, h32, w32);
        }
        acc = ring_acc_avxvnni(acc, state, move, orth_off, 4, wo);
        acc = ring_acc_avxvnni(acc, state, move, diag_off, 4, wd);
        acc = ring_acc_avxvnni(acc, state, move, knight_off, 8, wk);
        nl = hsum_epi32(acc);
    }
#elif defined(__AVX2__)
    {
        __m256i acc = _mm256_setzero_si256();
        int k;
        for (k = 0; k < NN_DIM; k += 16) {
            __m256i h = _mm256_cvtepu8_epi16(_mm_loadu_si128((const __m128i *)(ch + k)));
            __m256i w = _mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i *)(wp + k)));
            acc = _mm256_add_epi32(acc, _mm256_madd_epi16(w, h));
        }
        nl = hsum_epi32(acc);
        nl += ring_dot_avx2(state, move, orth_off, 4, wo);
        nl += ring_dot_avx2(state, move, diag_off, 4, wd);
        nl += ring_dot_avx2(state, move, knight_off, 8, wk);
    }
#else
    {
        int k;
        for (k = 0; k < NN_DIM; ++k) nl += (int32_t)wp[k] * (int32_t)ch[k];
        nl += ring_dot_scalar(state, move, orth_off, 4, wo);
        nl += ring_dot_scalar(state, move, diag_off, 4, wd);
        nl += ring_dot_scalar(state, move, knight_off, 8, wk);
    }
#endif
    return (int)(lin * 4 + nl / 64);
}

/* 轻量级线性策略分：仅累加四方向线型先验权重，用于 VCT/VCF 排序 */
int nn_policy_linear(const NnState *state, Move move, Stone side)
{
    const int32_t *raw = state->raw[offset(move.row, move.col)];
    const int16_t *table = nn_P[side == STONE_WHITE];
    return (int)table[pattern_id[raw[0]]] + (int)table[pattern_id[raw[1]]] +
           (int)table[pattern_id[raw[2]]] + (int)table[pattern_id[raw[3]]];
}

/* 返回空位四方向预计算威胁标志位的按位或 */
unsigned nn_cell_flags(const NnState *state, Move move)
{
    const int32_t *raw = state->raw[offset(move.row, move.col)];
    return (unsigned)pattern_flags[pattern_id[raw[0]]] |
           (unsigned)pattern_flags[pattern_id[raw[1]]] |
           (unsigned)pattern_flags[pattern_id[raw[2]]] |
           (unsigned)pattern_flags[pattern_id[raw[3]]];
}

/* 判断该空位落子后是否在单方向形成活四，或在至少两个方向同时形成冲四 */
int nn_cell_has_two_four_points(const NnState *state, Move move, Stone side)
{
    const int32_t *raw = state->raw[offset(move.row, move.col)];
    unsigned f_bit = side == STONE_BLACK ? NN_FLAG_BLACK_FOUR : NN_FLAG_WHITE_FOUR;
    unsigned of_bit = side == STONE_BLACK ? NN_FLAG_BLACK_OPEN_FOUR : NN_FLAG_WHITE_OPEN_FOUR;
    int d, total = 0;
    for (d = 0; d < 4; ++d) {
        unsigned fl = pattern_flags[pattern_id[raw[d]]];
        if (fl & of_bit) return 1;
        if (fl & f_bit) {
            if (++total >= 2) return 1;
        }
    }
    return 0;
}
