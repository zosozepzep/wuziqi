/* 外挂二进制开局库（GBK1 格式）实现：
 * 支持最高 2,000 万条定长 16 字节有序局面记录，结合 D4 八对称规范化与 16 位前缀桶索引
 * 实现微秒级查表。 */
#include "external_book.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EXT_BUCKET_BITS 16
#define EXT_BUCKET_COUNT (1u << EXT_BUCKET_BITS)
#define EXT_LOAD_CHUNK 1024u

/* 单条外挂开局库记录：规范化 64 位局面键、推荐着法坐标、标志位、手数与评估分 */
typedef struct {
    uint64_t key;
    unsigned char row;
    unsigned char col;
    unsigned char flags;
    unsigned char ply;
    int32_t eval;
} ExtBookEntry;

static ExtBookEntry *ext_entries = NULL;
static size_t ext_count = 0;
static int ext_max_ply = 0;
static uint32_t ext_buckets[EXT_BUCKET_COUNT + 1u];
static int ext_cleanup_registered = 0;

/* 预计算的 D4 对称坐标映射表与 SplitMix64 哈希表，降低运行时查表开销 */
static int ext_tables_ready = 0;
static unsigned char ext_d4_cell[8][225];
static uint64_t ext_cell_mix[225][2];
static uint64_t ext_base_hash[2];

/* 进程退出或重新加载前释放外挂开局库内存 */
static void external_book_cleanup(void)
{
    free(ext_entries);
    ext_entries = NULL;
    ext_count = 0;
    ext_max_ply = 0;
}

/* 小端序解码 32 位与 64 位无符号整数，保证跨平台读取二进制文件一致 */
static uint32_t read_le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t read_le64(const unsigned char *p)
{
    return (uint64_t)read_le32(p) | ((uint64_t)read_le32(p + 4) << 32);
}

/* SplitMix64 混合函数，用于生成与离线建库工具完全一致的 64 位局面键值 */
static uint64_t ext_book_mix(uint64_t value)
{
    value += UINT64_C(0x9e3779b97f4a7c15);
    value = (value ^ (value >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    value = (value ^ (value >> 27)) * UINT64_C(0x94d049bb133111eb);
    return value ^ (value >> 31);
}

/* 正向应用第 t 种（0..7）D4 正方形对称变换（旋转与水平镜像） */
static void ext_d4_apply(int t, int row, int col, int *out_r, int *out_c)
{
    int r = row, c = (t >= 4) ? (14 - col) : col;
    int k;
    for (k = 0; k < (t & 3); ++k) { int nr = c, nc = 14 - r; r = nr; c = nc; }
    *out_r = r;
    *out_c = c;
}

/* 逆向还原第 t 种 D4 变换，将规范着法坐标映射回当前棋盘坐标系 */
static void ext_d4_inv(int t, int row, int col, int *out_r, int *out_c)
{
    int r = row, c = col;
    int k, rot = (4 - (t & 3)) & 3;
    for (k = 0; k < rot; ++k) { int nr = c, nc = 14 - r; r = nr; c = nc; }
    if (t >= 4) c = 14 - c;
    *out_r = r;
    *out_c = c;
}

/* 初始化静态 D4 坐标映射表与格点哈希表（仅首次加载时执行） */
static void ext_init_tables(void)
{
    int t, r, c, sq;
    if (ext_tables_ready) return;
    ext_base_hash[0] = ext_book_mix(UINT64_C(15)) ^ ext_book_mix(UINT64_C(0xb1ac0000) + (uint64_t)STONE_BLACK);
    ext_base_hash[1] = ext_book_mix(UINT64_C(15)) ^ ext_book_mix(UINT64_C(0xb1ac0000) + (uint64_t)STONE_WHITE);
    for (sq = 0; sq < 225; ++sq) {
        ext_cell_mix[sq][0] = ext_book_mix((uint64_t)sq * UINT64_C(2) + (uint64_t)STONE_BLACK + UINT64_C(0x57355a51));
        ext_cell_mix[sq][1] = ext_book_mix((uint64_t)sq * UINT64_C(2) + (uint64_t)STONE_WHITE + UINT64_C(0x57355a51));
    }
    for (t = 0; t < 8; ++t) {
        for (r = 0; r < 15; ++r) {
            for (c = 0; c < 15; ++c) {
                int nr, nc;
                ext_d4_apply(t, r, c, &nr, &nc);
                ext_d4_cell[t][r * 15 + c] = (unsigned char)(nr * 15 + nc);
            }
        }
    }
    ext_tables_ready = 1;
}

/* 流式分块加载并校验 GBK1 开局库文件，同步构建 16 位前缀桶索引 */
int external_book_load(const char *path)
{
    FILE *fp;
    unsigned char hdr[24];
    unsigned char chunk[EXT_LOAD_CHUNK * 16u];
    uint32_t version, max_ply;
    uint64_t count, loaded = 0;
    uint32_t b;
    ExtBookEntry *items;

    external_book_cleanup();
    if (!path || !*path) return 0;
    ext_init_tables();
    if (!ext_cleanup_registered) {
        atexit(external_book_cleanup);
        ext_cleanup_registered = 1;
    }
    fp = fopen(path, "rb");
    if (!fp) return 0;
    if (fread(hdr, 1, sizeof(hdr), fp) != sizeof(hdr)) {
        fclose(fp);
        return 0;
    }
    if (memcmp(hdr, "GBK1", 4) != 0) {
        fclose(fp);
        return 0;
    }
    version = read_le32(hdr + 4);
    max_ply = read_le32(hdr + 8);
    count = read_le64(hdr + 16);
    if (version != 1 || max_ply > 225 || count == 0 || count > 20000000u) {
        fclose(fp);
        return 0;
    }
    items = (ExtBookEntry *)malloc((size_t)count * sizeof(ExtBookEntry));
    if (!items) {
        fclose(fp);
        return 0;
    }
    memset(ext_buckets, 0, sizeof(ext_buckets));

    while (loaded < count) {
        size_t want = (size_t)((count - loaded) < EXT_LOAD_CHUNK ? (count - loaded) : EXT_LOAD_CHUNK);
        size_t j;
        if (fread(chunk, 16u, want, fp) != want) {
            free(items);
            fclose(fp);
            return 0;
        }
        for (j = 0; j < want; ++j) {
            size_t idx = (size_t)loaded + j;
            const unsigned char *p = chunk + j * 16u;
            uint64_t key = read_le64(p);
            items[idx].key = key;
            items[idx].row = p[8];
            items[idx].col = p[9];
            items[idx].flags = p[10];
            items[idx].ply = p[11];
            items[idx].eval = (int32_t)read_le32(p + 12);
            if (idx > 0 && key < items[idx - 1].key) {
                free(items);
                fclose(fp);
                return 0;
            }
            ext_buckets[(size_t)(key >> (64 - EXT_BUCKET_BITS)) + 1u]++;
        }
        loaded += (uint64_t)want;
    }
    fclose(fp);

    /* 计算前缀和得到各 16 位前缀桶的起止边界，使二分查找区间大幅缩小 */
    for (b = 1u; b <= EXT_BUCKET_COUNT; ++b) {
        ext_buckets[b] += ext_buckets[b - 1u];
    }

    ext_entries = items;
    ext_count = (size_t)count;
    ext_max_ply = (int)max_ply;
    return 1;
}

int external_book_size(void)
{
    return (int)ext_count;
}

int external_book_max_ply(void)
{
    return ext_max_ply;
}

/* 查询当前局面在外挂库中的推荐着法：先稀疏收集已有棋子，再取 8 对称最小哈希查表 */
int external_book_lookup(const Board *board, Stone side, const RuleSet *rules, Move *out_move)
{
    int stones_sq[225];
    unsigned char stones_ci[225];
    int n_stones = 0;
    int r, c, i, t, best_t = 0;
    size_t low, high, bucket;
    uint64_t best_key = UINT64_C(0xffffffffffffffff);
    uint64_t base_hash;

    if (!ext_entries || !ext_count || !board || !rules || !out_move) return 0;
    if (board->size != 15 || board->move_count > ext_max_ply) return 0;
    if (!rules->name || strcmp(rules->name, "renju") != 0) return 0;

    /* 单遍稀疏扫描仅收集非空棋子（开局阶段通常不超过 24 枚） */
    for (r = 0; r < 15; ++r) {
        for (c = 0; c < 15; ++c) {
            Stone st = board->cells[r][c];
            if (st != STONE_EMPTY) {
                stones_sq[n_stones] = r * 15 + c;
                stones_ci[n_stones] = (unsigned char)(st == STONE_WHITE ? 1u : 0u);
                ++n_stones;
            }
        }
    }

    base_hash = ext_base_hash[side == STONE_WHITE ? 1 : 0];
    for (t = 0; t < 8; ++t) {
        const unsigned char *d4_map = ext_d4_cell[t];
        uint64_t h = base_hash;
        for (i = 0; i < n_stones; ++i) {
            h ^= ext_cell_mix[d4_map[stones_sq[i]]][stones_ci[i]];
        }
        if (t == 0 || h < best_key) {
            best_key = h;
            best_t = t;
        }
    }

    bucket = (size_t)(best_key >> (64 - EXT_BUCKET_BITS));
    low = (size_t)ext_buckets[bucket];
    high = (size_t)ext_buckets[bucket + 1u];
    while (low < high) {
        size_t mid = low + ((high - low) >> 1);
        if (ext_entries[mid].key == best_key) {
            Move mv;
            ext_d4_inv(best_t, (int)ext_entries[mid].row, (int)ext_entries[mid].col, &mv.row, &mv.col);
            if (board_contains(board, mv) && board_at(board, mv) == STONE_EMPTY &&
                rules_is_legal(rules, board, mv, side)) {
                *out_move = mv;
                return 1;
            }
            return 0;
        }
        if (ext_entries[mid].key < best_key) low = mid + 1u;
        else high = mid;
    }
    return 0;
}
