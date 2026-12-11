#include "external_book.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
static int ext_cleanup_registered = 0;

static void external_book_cleanup(void)
{
    free(ext_entries);
    ext_entries = NULL;
    ext_count = 0;
    ext_max_ply = 0;
}

static uint32_t read_le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t read_le64(const unsigned char *p)
{
    return (uint64_t)read_le32(p) | ((uint64_t)read_le32(p + 4) << 32);
}

static uint64_t ext_book_mix(uint64_t value)
{
    value += UINT64_C(0x9e3779b97f4a7c15);
    value = (value ^ (value >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    value = (value ^ (value >> 27)) * UINT64_C(0x94d049bb133111eb);
    return value ^ (value >> 31);
}

static void ext_d4_apply(int t, int row, int col, int *out_r, int *out_c)
{
    int r = row, c = (t >= 4) ? (14 - col) : col;
    int k;
    for (k = 0; k < (t & 3); ++k) { int nr = c, nc = 14 - r; r = nr; c = nc; }
    *out_r = r;
    *out_c = c;
}

static void ext_d4_inv(int t, int row, int col, int *out_r, int *out_c)
{
    int r = row, c = col;
    int k, rot = (4 - (t & 3)) & 3;
    for (k = 0; k < rot; ++k) { int nr = c, nc = 14 - r; r = nr; c = nc; }
    if (t >= 4) c = 14 - c;
    *out_r = r;
    *out_c = c;
}

int external_book_load(const char *path)
{
    FILE *fp;
    unsigned char hdr[24];
    uint32_t version, max_ply;
    uint64_t count, i;
    unsigned char *raw;
    ExtBookEntry *items;

    external_book_cleanup();
    if (!path || !*path) return 0;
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
    raw = (unsigned char *)malloc((size_t)count * 16u);
    items = (ExtBookEntry *)malloc((size_t)count * sizeof(ExtBookEntry));
    if (!raw || !items) {
        free(raw);
        free(items);
        fclose(fp);
        return 0;
    }
    if (fread(raw, 16u, (size_t)count, fp) != (size_t)count) {
        free(raw);
        free(items);
        fclose(fp);
        return 0;
    }
    fclose(fp);

    for (i = 0; i < count; ++i) {
        const unsigned char *p = raw + (size_t)i * 16u;
        items[i].key = read_le64(p);
        items[i].row = p[8];
        items[i].col = p[9];
        items[i].flags = p[10];
        items[i].ply = p[11];
        items[i].eval = (int32_t)read_le32(p + 12);
        if (i > 0 && items[i].key < items[i - 1].key) {
            free(raw);
            free(items);
            return 0;
        }
    }
    free(raw);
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

int external_book_lookup(const Board *board, Stone side, const RuleSet *rules, Move *out_move)
{
    int t, best_t = 0;
    size_t low, high;
    uint64_t best_key = UINT64_C(0xffffffffffffffff);
    uint64_t base_hash;

    if (!ext_entries || !ext_count || !board || !rules || !out_move) return 0;
    if (board->size != 15 || board->move_count > ext_max_ply) return 0;
    if (!rules->name || strcmp(rules->name, "course2025") != 0) return 0;

    base_hash = ext_book_mix(UINT64_C(15)) ^ ext_book_mix(UINT64_C(0xb1ac0000) + (uint64_t)side);
    for (t = 0; t < 8; ++t) {
        uint64_t h = base_hash;
        int r, c;
        for (r = 0; r < 15; ++r) {
            for (c = 0; c < 15; ++c) {
                Stone st = board->cells[r][c];
                if (st != STONE_EMPTY) {
                    int nr, nc;
                    ext_d4_apply(t, r, c, &nr, &nc);
                    h ^= ext_book_mix((uint64_t)(nr * 15 + nc) * UINT64_C(2) +
                                      (uint64_t)st + UINT64_C(0x57355a51));
                }
            }
        }
        if (t == 0 || h < best_key) {
            best_key = h;
            best_t = t;
        }
    }

    low = 0;
    high = ext_count;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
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
        if (ext_entries[mid].key < best_key) low = mid + 1;
        else high = mid;
    }
    return 0;
}
