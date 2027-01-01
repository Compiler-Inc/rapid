#define _POSIX_C_SOURCE 200809L
#include "diagnostics.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct DiagSource DiagSource;

/* Each record owns one allocation for its text, fix-its and extra ranges.
 * Stable indices keep note links valid across growth of the record array. */
typedef struct DiagRecord {
    Diagnostic diagnostic;
    const DiagSpan *spans;
    size_t span_count;
    size_t parent, first_note, last_note, next_note;
    uint64_t hash;
    void *storage;
} DiagRecord;

enum { DIAG_LOCAL_COUNTS = 8 };

struct DiagEngine {
    DiagOptions options;
    DiagSource **sources;
    size_t source_count, source_cap;
    DiagRecord *items;
    size_t count, capacity;
    size_t *slots;
    size_t slot_count;
    size_t *match_counts, match_capacity;
    size_t totals[DIAG_SEVERITY_COUNT], limited;
    bool suppressed[DIAG_CODE_COUNT];
};

static char *copy_string(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static bool grow(void **buffer, size_t *cap, size_t size, size_t need) {
    if (need <= *cap) return true;
    size_t n = *cap ? *cap : 8;
    while (n < need) {
        if (n > SIZE_MAX / 2) return false;
        n *= 2;
    }
    if (n > SIZE_MAX / size) return false;
    void *p = realloc(*buffer, size * n);
    if (!p) return false;
    *buffer = p;
    *cap = n;
    return true;
}

/* SOURCE MANAGER */

/* Sparse scalar-boundary checkpoints keep random access to long lines
 * bounded without allocating a column map for every byte. */
typedef struct ColumnPoint {
    size_t offset, column, display;
    unsigned char emoji; /* presentation state at this scalar boundary */
} ColumnPoint;

struct DiagSource {
    char *path, *text;
    size_t length;
    size_t *starts, line_count;
    ColumnPoint *points;
    size_t point_count;
};

static void free_source(DiagSource *s) {
    if (!s) return;
    free(s->path);
    free(s->text);
    free(s->starts);
    free(s->points);
    free(s);
}

static size_t decode_utf8(const char *p, size_t remaining, uint32_t *scalar) {
    if (!remaining) return 0;
    const unsigned char *bytes = (const unsigned char *)p;
    unsigned lead = bytes[0];
    if (lead < 0x80) {
        *scalar = lead;
        return 1;
    }
    *scalar = 0xfffd;
    if (lead < 0xc2 || lead > 0xf4) return 1;
    size_t n = lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
    if (remaining < n) return 1;
    uint32_t value = lead & (0x7f >> n);
    for (size_t i = 1; i < n; i++) {
        if ((bytes[i] & 0xc0) != 0x80) return 1;
        value = (value << 6) | (bytes[i] & 0x3f);
    }
    if ((n == 3 && value < 0x800) || (n == 4 && value < 0x10000) ||
        (value >= 0xd800 && value <= 0xdfff) || value > 0x10ffff) return 1;
    *scalar = value;
    return n;
}

static bool source_boundary(const DiagSource *s, size_t offset) {
    if (!s || offset > s->length) return false;
    if (offset == s->length || (s->text[offset] & 0xc0) != 0x80) return true;
    /* A stray continuation byte counts as its own replacement scalar. */
    for (size_t n = 1; n <= 3 && n <= offset; n++) {
        size_t start = offset - n;
        if ((s->text[start] & 0xc0) == 0x80) continue;
        uint32_t scalar;
        return decode_utf8(s->text + start, s->length - start, &scalar) <= n;
    }
    return true;
}

typedef struct ScalarInterval {
    uint32_t first, last;
} ScalarInterval;

static bool in_intervals(uint32_t value, const ScalarInterval *ranges, size_t count) {
    size_t lo = 0, hi = count;
    while (lo < hi) {
        size_t i = lo + (hi - lo) / 2;
        if (value < ranges[i].first) hi = i;
        else if (value > ranges[i].last) lo = i + 1;
        else return true;
    }
    return false;
}

/* Display cells are independent of the process locale. The interval lists
 * use Unicode 17.0.0: Mn/Me/Cf, medial and final Jamo, and emoji modifiers
 * occupy no cells. Assigned wide and fullwidth scalars occupy two. */
static size_t scalar_width(uint32_t scalar, size_t display, unsigned tab_width) {
    if (scalar == '\t') return tab_width - display % tab_width;
    if (scalar < 0x80) return 1;
    static const ScalarInterval zero[] = {
        {0xad, 0xad}, {0x300, 0x36f}, {0x483, 0x489}, {0x591, 0x5bd},
        {0x5bf, 0x5bf}, {0x5c1, 0x5c2}, {0x5c4, 0x5c5}, {0x5c7, 0x5c7},
        {0x600, 0x605}, {0x610, 0x61a}, {0x61c, 0x61c}, {0x64b, 0x65f},
        {0x670, 0x670}, {0x6d6, 0x6dd}, {0x6df, 0x6e4}, {0x6e7, 0x6e8},
        {0x6ea, 0x6ed}, {0x70f, 0x70f}, {0x711, 0x711}, {0x730, 0x74a},
        {0x7a6, 0x7b0}, {0x7eb, 0x7f3}, {0x7fd, 0x7fd}, {0x816, 0x819},
        {0x81b, 0x823}, {0x825, 0x827}, {0x829, 0x82d}, {0x859, 0x85b},
        {0x890, 0x891}, {0x897, 0x89f}, {0x8ca, 0x902}, {0x93a, 0x93a},
        {0x93c, 0x93c}, {0x941, 0x948}, {0x94d, 0x94d}, {0x951, 0x957},
        {0x962, 0x963}, {0x981, 0x981}, {0x9bc, 0x9bc}, {0x9c1, 0x9c4},
        {0x9cd, 0x9cd}, {0x9e2, 0x9e3}, {0x9fe, 0x9fe}, {0xa01, 0xa02},
        {0xa3c, 0xa3c}, {0xa41, 0xa42}, {0xa47, 0xa48}, {0xa4b, 0xa4d},
        {0xa51, 0xa51}, {0xa70, 0xa71}, {0xa75, 0xa75}, {0xa81, 0xa82},
        {0xabc, 0xabc}, {0xac1, 0xac5}, {0xac7, 0xac8}, {0xacd, 0xacd},
        {0xae2, 0xae3}, {0xafa, 0xaff}, {0xb01, 0xb01}, {0xb3c, 0xb3c},
        {0xb3f, 0xb3f}, {0xb41, 0xb44}, {0xb4d, 0xb4d}, {0xb55, 0xb56},
        {0xb62, 0xb63}, {0xb82, 0xb82}, {0xbc0, 0xbc0}, {0xbcd, 0xbcd},
        {0xc00, 0xc00}, {0xc04, 0xc04}, {0xc3c, 0xc3c}, {0xc3e, 0xc40},
        {0xc46, 0xc48}, {0xc4a, 0xc4d}, {0xc55, 0xc56}, {0xc62, 0xc63},
        {0xc81, 0xc81}, {0xcbc, 0xcbc}, {0xcbf, 0xcbf}, {0xcc6, 0xcc6},
        {0xccc, 0xccd}, {0xce2, 0xce3}, {0xd00, 0xd01}, {0xd3b, 0xd3c},
        {0xd41, 0xd44}, {0xd4d, 0xd4d}, {0xd62, 0xd63}, {0xd81, 0xd81},
        {0xdca, 0xdca}, {0xdd2, 0xdd4}, {0xdd6, 0xdd6}, {0xe31, 0xe31},
        {0xe34, 0xe3a}, {0xe47, 0xe4e}, {0xeb1, 0xeb1}, {0xeb4, 0xebc},
        {0xec8, 0xece}, {0xf18, 0xf19}, {0xf35, 0xf35}, {0xf37, 0xf37},
        {0xf39, 0xf39}, {0xf71, 0xf7e}, {0xf80, 0xf84}, {0xf86, 0xf87},
        {0xf8d, 0xf97}, {0xf99, 0xfbc}, {0xfc6, 0xfc6}, {0x102d, 0x1030},
        {0x1032, 0x1037}, {0x1039, 0x103a}, {0x103d, 0x103e}, {0x1058, 0x1059},
        {0x105e, 0x1060}, {0x1071, 0x1074}, {0x1082, 0x1082}, {0x1085, 0x1086},
        {0x108d, 0x108d}, {0x109d, 0x109d}, {0x1160, 0x11ff}, {0x135d, 0x135f},
        {0x1712, 0x1714}, {0x1732, 0x1733}, {0x1752, 0x1753}, {0x1772, 0x1773},
        {0x17b4, 0x17b5}, {0x17b7, 0x17bd}, {0x17c6, 0x17c6}, {0x17c9, 0x17d3},
        {0x17dd, 0x17dd}, {0x180b, 0x180f}, {0x1885, 0x1886}, {0x18a9, 0x18a9},
        {0x1920, 0x1922}, {0x1927, 0x1928}, {0x1932, 0x1932}, {0x1939, 0x193b},
        {0x1a17, 0x1a18}, {0x1a1b, 0x1a1b}, {0x1a56, 0x1a56}, {0x1a58, 0x1a5e},
        {0x1a60, 0x1a60}, {0x1a62, 0x1a62}, {0x1a65, 0x1a6c}, {0x1a73, 0x1a7c},
        {0x1a7f, 0x1a7f}, {0x1ab0, 0x1add}, {0x1ae0, 0x1aeb}, {0x1b00, 0x1b03},
        {0x1b34, 0x1b34}, {0x1b36, 0x1b3a}, {0x1b3c, 0x1b3c}, {0x1b42, 0x1b42},
        {0x1b6b, 0x1b73}, {0x1b80, 0x1b81}, {0x1ba2, 0x1ba5}, {0x1ba8, 0x1ba9},
        {0x1bab, 0x1bad}, {0x1be6, 0x1be6}, {0x1be8, 0x1be9}, {0x1bed, 0x1bed},
        {0x1bef, 0x1bf1}, {0x1c2c, 0x1c33}, {0x1c36, 0x1c37}, {0x1cd0, 0x1cd2},
        {0x1cd4, 0x1ce0}, {0x1ce2, 0x1ce8}, {0x1ced, 0x1ced}, {0x1cf4, 0x1cf4},
        {0x1cf8, 0x1cf9}, {0x1dc0, 0x1dff}, {0x200b, 0x200f}, {0x202a, 0x202e},
        {0x2060, 0x2064}, {0x2066, 0x206f}, {0x20d0, 0x20f0}, {0x2cef, 0x2cf1},
        {0x2d7f, 0x2d7f}, {0x2de0, 0x2dff}, {0x302a, 0x302d}, {0x3099, 0x309a},
        {0xa66f, 0xa672}, {0xa674, 0xa67d}, {0xa69e, 0xa69f}, {0xa6f0, 0xa6f1},
        {0xa802, 0xa802}, {0xa806, 0xa806}, {0xa80b, 0xa80b}, {0xa825, 0xa826},
        {0xa82c, 0xa82c}, {0xa8c4, 0xa8c5}, {0xa8e0, 0xa8f1}, {0xa8ff, 0xa8ff},
        {0xa926, 0xa92d}, {0xa947, 0xa951}, {0xa980, 0xa982}, {0xa9b3, 0xa9b3},
        {0xa9b6, 0xa9b9}, {0xa9bc, 0xa9bd}, {0xa9e5, 0xa9e5}, {0xaa29, 0xaa2e},
        {0xaa31, 0xaa32}, {0xaa35, 0xaa36}, {0xaa43, 0xaa43}, {0xaa4c, 0xaa4c},
        {0xaa7c, 0xaa7c}, {0xaab0, 0xaab0}, {0xaab2, 0xaab4}, {0xaab7, 0xaab8},
        {0xaabe, 0xaabf}, {0xaac1, 0xaac1}, {0xaaec, 0xaaed}, {0xaaf6, 0xaaf6},
        {0xabe5, 0xabe5}, {0xabe8, 0xabe8}, {0xabed, 0xabed}, {0xfb1e, 0xfb1e},
        {0xfe00, 0xfe0f}, {0xfe20, 0xfe2f}, {0xfeff, 0xfeff}, {0xfff9, 0xfffb},
        {0x101fd, 0x101fd}, {0x102e0, 0x102e0}, {0x10376, 0x1037a}, {0x10a01, 0x10a03},
        {0x10a05, 0x10a06}, {0x10a0c, 0x10a0f}, {0x10a38, 0x10a3a}, {0x10a3f, 0x10a3f},
        {0x10ae5, 0x10ae6}, {0x10d24, 0x10d27}, {0x10d69, 0x10d6d}, {0x10eab, 0x10eac},
        {0x10efa, 0x10eff}, {0x10f46, 0x10f50}, {0x10f82, 0x10f85}, {0x11001, 0x11001},
        {0x11038, 0x11046}, {0x11070, 0x11070}, {0x11073, 0x11074}, {0x1107f, 0x11081},
        {0x110b3, 0x110b6}, {0x110b9, 0x110ba}, {0x110bd, 0x110bd}, {0x110c2, 0x110c2},
        {0x110cd, 0x110cd}, {0x11100, 0x11102}, {0x11127, 0x1112b}, {0x1112d, 0x11134},
        {0x11173, 0x11173}, {0x11180, 0x11181}, {0x111b6, 0x111be}, {0x111c9, 0x111cc},
        {0x111cf, 0x111cf}, {0x1122f, 0x11231}, {0x11234, 0x11234}, {0x11236, 0x11237},
        {0x1123e, 0x1123e}, {0x11241, 0x11241}, {0x112df, 0x112df}, {0x112e3, 0x112ea},
        {0x11300, 0x11301}, {0x1133b, 0x1133c}, {0x11340, 0x11340}, {0x11366, 0x1136c},
        {0x11370, 0x11374}, {0x113bb, 0x113c0}, {0x113ce, 0x113ce}, {0x113d0, 0x113d0},
        {0x113d2, 0x113d2}, {0x113e1, 0x113e2}, {0x11438, 0x1143f}, {0x11442, 0x11444},
        {0x11446, 0x11446}, {0x1145e, 0x1145e}, {0x114b3, 0x114b8}, {0x114ba, 0x114ba},
        {0x114bf, 0x114c0}, {0x114c2, 0x114c3}, {0x115b2, 0x115b5}, {0x115bc, 0x115bd},
        {0x115bf, 0x115c0}, {0x115dc, 0x115dd}, {0x11633, 0x1163a}, {0x1163d, 0x1163d},
        {0x1163f, 0x11640}, {0x116ab, 0x116ab}, {0x116ad, 0x116ad}, {0x116b0, 0x116b5},
        {0x116b7, 0x116b7}, {0x1171d, 0x1171d}, {0x1171f, 0x1171f}, {0x11722, 0x11725},
        {0x11727, 0x1172b}, {0x1182f, 0x11837}, {0x11839, 0x1183a}, {0x1193b, 0x1193c},
        {0x1193e, 0x1193e}, {0x11943, 0x11943}, {0x119d4, 0x119d7}, {0x119da, 0x119db},
        {0x119e0, 0x119e0}, {0x11a01, 0x11a0a}, {0x11a33, 0x11a38}, {0x11a3b, 0x11a3e},
        {0x11a47, 0x11a47}, {0x11a51, 0x11a56}, {0x11a59, 0x11a5b}, {0x11a8a, 0x11a96},
        {0x11a98, 0x11a99}, {0x11b60, 0x11b60}, {0x11b62, 0x11b64}, {0x11b66, 0x11b66},
        {0x11c30, 0x11c36}, {0x11c38, 0x11c3d}, {0x11c3f, 0x11c3f}, {0x11c92, 0x11ca7},
        {0x11caa, 0x11cb0}, {0x11cb2, 0x11cb3}, {0x11cb5, 0x11cb6}, {0x11d31, 0x11d36},
        {0x11d3a, 0x11d3a}, {0x11d3c, 0x11d3d}, {0x11d3f, 0x11d45}, {0x11d47, 0x11d47},
        {0x11d90, 0x11d91}, {0x11d95, 0x11d95}, {0x11d97, 0x11d97}, {0x11ef3, 0x11ef4},
        {0x11f00, 0x11f01}, {0x11f36, 0x11f3a}, {0x11f40, 0x11f40}, {0x11f42, 0x11f42},
        {0x11f5a, 0x11f5a}, {0x13430, 0x13440}, {0x13447, 0x13455}, {0x1611e, 0x16129},
        {0x1612d, 0x1612f}, {0x16af0, 0x16af4}, {0x16b30, 0x16b36}, {0x16f4f, 0x16f4f},
        {0x16f8f, 0x16f92}, {0x16fe4, 0x16fe4}, {0x1bc9d, 0x1bc9e}, {0x1bca0, 0x1bca3},
        {0x1cf00, 0x1cf2d}, {0x1cf30, 0x1cf46}, {0x1d167, 0x1d169}, {0x1d173, 0x1d182},
        {0x1d185, 0x1d18b}, {0x1d1aa, 0x1d1ad}, {0x1d242, 0x1d244}, {0x1da00, 0x1da36},
        {0x1da3b, 0x1da6c}, {0x1da75, 0x1da75}, {0x1da84, 0x1da84}, {0x1da9b, 0x1da9f},
        {0x1daa1, 0x1daaf}, {0x1e000, 0x1e006}, {0x1e008, 0x1e018}, {0x1e01b, 0x1e021},
        {0x1e023, 0x1e024}, {0x1e026, 0x1e02a}, {0x1e08f, 0x1e08f}, {0x1e130, 0x1e136},
        {0x1e2ae, 0x1e2ae}, {0x1e2ec, 0x1e2ef}, {0x1e4ec, 0x1e4ef}, {0x1e5ee, 0x1e5ef},
        {0x1e6e3, 0x1e6e3}, {0x1e6e6, 0x1e6e6}, {0x1e6ee, 0x1e6ef}, {0x1e6f5, 0x1e6f5},
        {0x1e8d0, 0x1e8d6}, {0x1e944, 0x1e94a}, {0x1f3fb, 0x1f3ff}, {0xe0001, 0xe0001},
        {0xe0020, 0xe007f}, {0xe0100, 0xe01ef},
    };
    static const ScalarInterval wide[] = {
        {0x1100, 0x115f}, {0x231a, 0x231b}, {0x2329, 0x232a}, {0x23e9, 0x23ec},
        {0x23f0, 0x23f0}, {0x23f3, 0x23f3}, {0x25fd, 0x25fe}, {0x2614, 0x2615},
        {0x2630, 0x2637}, {0x2648, 0x2653}, {0x267f, 0x267f}, {0x268a, 0x268f},
        {0x2693, 0x2693}, {0x26a1, 0x26a1}, {0x26aa, 0x26ab}, {0x26bd, 0x26be},
        {0x26c4, 0x26c5}, {0x26ce, 0x26ce}, {0x26d4, 0x26d4}, {0x26ea, 0x26ea},
        {0x26f2, 0x26f3}, {0x26f5, 0x26f5}, {0x26fa, 0x26fa}, {0x26fd, 0x26fd},
        {0x2705, 0x2705}, {0x270a, 0x270b}, {0x2728, 0x2728}, {0x274c, 0x274c},
        {0x274e, 0x274e}, {0x2753, 0x2755}, {0x2757, 0x2757}, {0x2795, 0x2797},
        {0x27b0, 0x27b0}, {0x27bf, 0x27bf}, {0x2b1b, 0x2b1c}, {0x2b50, 0x2b50},
        {0x2b55, 0x2b55}, {0x2e80, 0x2e99}, {0x2e9b, 0x2ef3}, {0x2f00, 0x2fd5},
        {0x2ff0, 0x303e}, {0x3041, 0x3096}, {0x3099, 0x30ff}, {0x3105, 0x312f},
        {0x3131, 0x318e}, {0x3190, 0x31e5}, {0x31ef, 0x321e}, {0x3220, 0x3247},
        {0x3250, 0xa48c}, {0xa490, 0xa4c6}, {0xa960, 0xa97c}, {0xac00, 0xd7a3},
        {0xf900, 0xfa6d}, {0xfa70, 0xfad9}, {0xfe10, 0xfe19}, {0xfe30, 0xfe52},
        {0xfe54, 0xfe66}, {0xfe68, 0xfe6b}, {0xff01, 0xff60}, {0xffe0, 0xffe6},
        {0x16fe0, 0x16fe4}, {0x16ff0, 0x16ff6}, {0x17000, 0x18cd5}, {0x18cff, 0x18d1e},
        {0x18d80, 0x18df2}, {0x1aff0, 0x1aff3}, {0x1aff5, 0x1affb}, {0x1affd, 0x1affe},
        {0x1b000, 0x1b122}, {0x1b132, 0x1b132}, {0x1b150, 0x1b152}, {0x1b155, 0x1b155},
        {0x1b164, 0x1b167}, {0x1b170, 0x1b2fb}, {0x1d300, 0x1d356}, {0x1d360, 0x1d376},
        {0x1f004, 0x1f004}, {0x1f0cf, 0x1f0cf}, {0x1f18e, 0x1f18e}, {0x1f191, 0x1f19a},
        {0x1f200, 0x1f202}, {0x1f210, 0x1f23b}, {0x1f240, 0x1f248}, {0x1f250, 0x1f251},
        {0x1f260, 0x1f265}, {0x1f300, 0x1f320}, {0x1f32d, 0x1f335}, {0x1f337, 0x1f37c},
        {0x1f37e, 0x1f393}, {0x1f3a0, 0x1f3ca}, {0x1f3cf, 0x1f3d3}, {0x1f3e0, 0x1f3f0},
        {0x1f3f4, 0x1f3f4}, {0x1f3f8, 0x1f43e}, {0x1f440, 0x1f440}, {0x1f442, 0x1f4fc},
        {0x1f4ff, 0x1f53d}, {0x1f54b, 0x1f54e}, {0x1f550, 0x1f567}, {0x1f57a, 0x1f57a},
        {0x1f595, 0x1f596}, {0x1f5a4, 0x1f5a4}, {0x1f5fb, 0x1f64f}, {0x1f680, 0x1f6c5},
        {0x1f6cc, 0x1f6cc}, {0x1f6d0, 0x1f6d2}, {0x1f6d5, 0x1f6d8}, {0x1f6dc, 0x1f6df},
        {0x1f6eb, 0x1f6ec}, {0x1f6f4, 0x1f6fc}, {0x1f7e0, 0x1f7eb}, {0x1f7f0, 0x1f7f0},
        {0x1f90c, 0x1f93a}, {0x1f93c, 0x1f945}, {0x1f947, 0x1f9ff}, {0x1fa70, 0x1fa7c},
        {0x1fa80, 0x1fa8a}, {0x1fa8e, 0x1fac6}, {0x1fac8, 0x1fac8}, {0x1facd, 0x1fadc},
        {0x1fadf, 0x1faea}, {0x1faef, 0x1faf8}, {0x20000, 0x2a6df}, {0x2a700, 0x2b81d},
        {0x2b820, 0x2cead}, {0x2ceb0, 0x2ebe0}, {0x2ebf0, 0x2ee5d}, {0x2f800, 0x2fa1d},
        {0x30000, 0x3134a}, {0x31350, 0x33479},
    };
    if (in_intervals(scalar, zero, sizeof(zero) / sizeof(zero[0]))) return 0;
    return in_intervals(scalar, wide, sizeof(wide) / sizeof(wide[0])) ? 2 : 1;
}

/* Carry presentation state across the same sparse checkpoints used for
 * scalar columns. Joined pictographs, modifiers and variation selectors
 * affect display cells only, never the byte or scalar coordinate. */
static size_t display_width(uint32_t c, size_t display, unsigned tabs, unsigned char *state) {
    enum { NONE, NARROW, WIDE, JOINED, KEY };
    size_t width = scalar_width(c, display, tabs);
    if (c == 0x200d) {
        *state = *state == WIDE ? JOINED : NONE;
        return 0;
    }
    if (((c == 0xfe0f || (c >= 0x1f3fb && c <= 0x1f3ff)) && *state == NARROW) ||
        ((c == 0xfe0f || c == 0x20e3) && *state == KEY)) {
        *state = WIDE;
        return 1;
    }
    if (!width) return 0;
    if ((c >= 0x1f000 && c <= 0x1faff) || (c >= 0x2194 && c <= 0x2bff) ||
        c == 0xa9 || c == 0xae || c == 0x203c || c == 0x2049 || c == 0x2122 ||
        c == 0x2139 || c == 0x3030 || c == 0x303d || c == 0x3297 || c == 0x3299) {
        if (*state == JOINED) {
            *state = WIDE;
            return 0;
        }
        *state = width == 2 ? WIDE : NARROW;
    } else {
        *state = (c == '#' || c == '*' || (c >= '0' && c <= '9')) ? KEY : NONE;
    }
    return width;
}

static bool advance_column(const DiagSource *s, ColumnPoint *point, unsigned tabs, size_t limit) {
    uint32_t scalar;
    size_t n = decode_utf8(s->text + point->offset, s->length - point->offset, &scalar);
    if (!n || n > limit - point->offset) return false;
    size_t width = display_width(scalar, point->display, tabs, &point->emoji);
    if (width >= SIZE_MAX - point->display) return false;
    point->display += width;
    point->column++;
    point->offset += n;
    return true;
}

static bool index_source(DiagSource *s, unsigned tabs) {
    size_t line_cap = 0, point_cap = 0, checkpoint = 0;
    void *starts = NULL, *points = NULL;
    if (!grow(&starts, &line_cap, sizeof(*s->starts), 1)) return false;
    s->starts = starts;
    s->starts[s->line_count++] = 0;
    ColumnPoint point = {0};
    while (point.offset < s->length) {
        char c = s->text[point.offset];
        if (c == '\r' || c == '\n') {
            point.offset++;
            if (c == '\r' && s->text[point.offset] == '\n') point.offset++;
            if (!grow(&starts, &line_cap, sizeof(*s->starts), s->line_count + 1))
                return false;
            s->starts = starts;
            s->starts[s->line_count++] = point.offset;
            checkpoint = point.offset;
            point = (ColumnPoint){.offset = point.offset};
            continue;
        }
        if (!advance_column(s, &point, tabs, s->length)) return false;
        if (point.offset - checkpoint >= 128) {
            if (!grow(&points, &point_cap, sizeof(*s->points), s->point_count + 1))
                return false;
            s->points = points;
            s->points[s->point_count++] = point;
            checkpoint = point.offset;
        }
    }
    return true;
}

DiagFile diag_add_source(DiagEngine *engine, const char *path, const char *text, size_t length) {
    if (!engine || !path || !*path || (!text && length) || length == SIZE_MAX ||
        engine->source_count >= UINT32_MAX) return 0;
    DiagSource *s = calloc(1, sizeof(*s));
    if (!s) return 0;
    s->path = copy_string(path);
    s->text = malloc(length + 1);
    if (!s->path || !s->text) {
        free_source(s);
        return 0;
    }
    if (length) memcpy(s->text, text, length);
    s->text[length] = '\0';
    s->length = length;
    void *sources = engine->sources;
    if (!index_source(s, engine->options.tab_width) ||
        !grow(&sources, &engine->source_cap, sizeof(*engine->sources),
              engine->source_count + 1)) {
        free_source(s);
        return 0;
    }
    engine->sources = sources;
    engine->sources[engine->source_count++] = s;
    return (DiagFile)engine->source_count;
}

static const DiagSource *source_for_file(const DiagEngine *engine, DiagFile file) {
    if (!engine || !file || file > engine->source_count) return NULL;
    return engine->sources[file - 1];
}

const char *diag_path(const DiagEngine *engine, DiagFile file) {
    const DiagSource *s = source_for_file(engine, file);
    return s ? s->path : NULL;
}

const char *diag_line(const DiagEngine *engine, DiagFile file, size_t line, size_t *length) {
    const DiagSource *s = source_for_file(engine, file);
    if (length) *length = 0;
    if (!s || !line || line > s->line_count) return NULL;
    size_t start = s->starts[line - 1];
    size_t end = line < s->line_count ? s->starts[line] : s->length;
    if (end > start && s->text[end - 1] == '\n') end--;
    if (end > start && s->text[end - 1] == '\r') end--;
    if (length) *length = end - start;
    return s->text + start;
}

static ColumnPoint column_at(const DiagEngine *engine, const DiagSource *s,
                             size_t start, size_t offset) {
    ColumnPoint point = { .offset = start };
    if (offset - start >= 128) {
        size_t lo = 0;
        size_t hi = s->point_count;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (s->points[mid].offset <= offset) lo = mid + 1;
            else hi = mid;
        }
        if (lo && s->points[lo - 1].offset >= start) point = s->points[lo - 1];
    }
    while (point.offset < offset) {
        if (!advance_column(s, &point, engine->options.tab_width, offset)) break;
    }
    return point;
}

bool diag_locate(const DiagEngine *engine, DiagFile file, size_t offset, DiagLocation *out) {
    const DiagSource *s = source_for_file(engine, file);
    if (!s || !out || offset > s->length) return false;
    /* Both bytes of CRLF map to the visible end of the preceding line. */
    if (offset && s->text[offset] == '\n' && s->text[offset - 1] == '\r') offset--;
    size_t lo = 0, hi = s->line_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (s->starts[mid] <= offset) lo = mid + 1;
        else hi = mid;
    }
    size_t line = lo, start = s->starts[line - 1];
    ColumnPoint point = column_at(engine, s, start, offset);
    *out = (DiagLocation){line, point.column + 1, point.offset - start + 1, point.display + 1};
    return true;
}

/* DIAGNOSTIC ENGINE */

/* Stable identifiers are serialized. Numeric codes remain internal. */
static const DiagDescriptor registry[DIAG_CODE_COUNT] = {
    [DIAG_CUSTOM] = {"custom", "general", "compiler diagnostic", DIAG_ERROR},
    [DIAG_EXPECTED_TOKEN] = {"expected_token", "parser", "expected token", DIAG_ERROR},
    [DIAG_EXPECTED_EXPRESSION] = {"expected_expr", "parser", "expected expression", DIAG_ERROR},
    [DIAG_UNTERMINATED_STRING] = {"unterminated_string_literal", "parser",
                                  "unterminated string literal", DIAG_ERROR},
    [DIAG_TYPE_MISMATCH] = {"cannot_convert_value", "typecheck",
                            "cannot convert value to expected type", DIAG_ERROR},
    [DIAG_MISSING_ARGUMENT] = {"missing_argument", "typecheck",
                               "missing argument in call", DIAG_ERROR},
    [DIAG_AMBIGUOUS_USE] = {"ambiguous_use", "typecheck", "ambiguous use of declaration", DIAG_ERROR},
    [DIAG_OPTIONAL_UNWRAP] = {"optional_not_unwrapped", "typecheck",
                              "value of optional type must be unwrapped", DIAG_ERROR},
    [DIAG_UNRESOLVED_NAME] = {"unresolved_identifier", "sema",
                              "cannot find identifier in scope", DIAG_ERROR},
    [DIAG_INVALID_REDECLARATION] = {"invalid_redecl", "sema", "invalid redeclaration", DIAG_ERROR},
    [DIAG_UNUSED_VARIABLE] = {"unused_variable", "sema",
                              "variable was never used", DIAG_WARNING},
    [DIAG_PREVIOUS_DECL] = {"previous_decl", "sema", "previously declared here", DIAG_NOTE},
    [DIAG_UNSUPPORTED_LOWERING] = {"unsupported_lowering", "codegen",
                                   "cannot lower expression", DIAG_ERROR},
    [DIAG_INVALID_LAYOUT] = {"invalid_type_layout", "codegen", "invalid type layout", DIAG_ERROR},
    [DIAG_SPECIALIZATION] = {"generic_specialization", "codegen",
                             "specialized generic function", DIAG_REMARK},
    [DIAG_MISSING_AWAIT] = {"missing_await", "concurrency",
                            "expression is 'async' but is not marked with 'await'", DIAG_ERROR},
    [DIAG_NON_SENDABLE] = {"non_sendable_type", "concurrency",
                           "non-sendable type crosses an isolation boundary", DIAG_WARNING},
    [DIAG_ACTOR_ISOLATION] = {"actor_isolated_reference", "isolation",
                              "actor-isolated declaration used in a nonisolated context", DIAG_ERROR},
    [DIAG_MAIN_ACTOR] = {"main_actor_isolated_call", "isolation",
                         "call to main actor-isolated function in a nonisolated context", DIAG_ERROR}
};

const DiagDescriptor *diag_descriptor(DiagCode code) {
    return (unsigned)code < DIAG_CODE_COUNT ? &registry[code] : NULL;
}

const DiagDescriptor *diag_find_code(const char *id) {
    if (!id) return NULL;
    for (size_t i = 0; i < DIAG_CODE_COUNT; i++)
        if (!strcmp(registry[i].id, id)) return &registry[i];
    return NULL;
}

const char *diag_severity_name(DiagSeverity severity) {
    static const char *const names[] = {"error", "warning", "note", "remark"};
    return (unsigned)severity < DIAG_SEVERITY_COUNT ? names[severity] : NULL;
}

DiagEngine *diag_create(const DiagOptions *options) {
    if (options && options->warnings_as_errors && options->suppress_warnings) return NULL;
    DiagEngine *e = calloc(1, sizeof(*e));
    if (!e) return NULL;
    if (options) e->options = *options;
    if (!e->options.tab_width) e->options.tab_width = 4;
    return e;
}

void diag_clear(DiagEngine *e) {
    if (!e) return;
    for (size_t i = 0; i < e->count; i++) free(e->items[i].storage);
    e->count = e->limited = 0;
    memset(e->totals, 0, sizeof(e->totals));
    if (e->slots) memset(e->slots, 0, e->slot_count * sizeof(*e->slots));
}

void diag_destroy(DiagEngine *e) {
    if (!e) return;
    diag_clear(e);
    for (size_t i = 0; i < e->source_count; i++) free_source(e->sources[i]);
    free(e->sources);
    free(e->items);
    free(e->match_counts);
    free(e->slots);
    free(e);
}

bool diag_suppress(DiagEngine *e, DiagCode code, bool suppress) {
    if (!e || !diag_descriptor(code)) return false;
    e->suppressed[code] = suppress;
    return true;
}

bool diag_set_warning_flags(DiagEngine *e, bool as_errors, bool suppress) {
    if (!e || (as_errors && suppress)) return false;
    e->options.warnings_as_errors = as_errors;
    e->options.suppress_warnings = suppress;
    return true;
}

bool diag_apply_flag(DiagEngine *e, const char *flag) {
    if (!e || !flag) return false;
    if (!strcmp(flag, "-warnings-as-errors"))
        return diag_set_warning_flags(e, true, e->options.suppress_warnings);
    if (!strcmp(flag, "-no-warnings-as-errors"))
        return diag_set_warning_flags(e, false, e->options.suppress_warnings);
    if (!strcmp(flag, "-suppress-warnings"))
        return diag_set_warning_flags(e, e->options.warnings_as_errors, true);
    return false;
}

static DiagResult emission_policy(const DiagEngine *e, DiagCode code, DiagSeverity *severity) {
    if (!e || !diag_descriptor(code) || (unsigned)*severity >= DIAG_SEVERITY_COUNT)
        return DIAG_INVALID;
    if (e->suppressed[code] || (*severity == DIAG_WARNING && e->options.suppress_warnings))
        return DIAG_SUPPRESSED;
    if (*severity == DIAG_WARNING && e->options.warnings_as_errors) *severity = DIAG_ERROR;
    if (*severity == DIAG_ERROR && e->options.error_limit &&
        e->totals[DIAG_ERROR] >= e->options.error_limit) return DIAG_LIMIT_REACHED;
    return DIAG_RECORDED;
}

bool diag_would_emit(const DiagEngine *e, DiagCode code, DiagSeverity severity) {
    return emission_policy(e, code, &severity) == DIAG_RECORDED;
}

size_t diag_count(const DiagEngine *e) {
    return e ? e->count : 0;
}

size_t diag_severity_count(const DiagEngine *e, DiagSeverity severity) {
    return e && (unsigned)severity < DIAG_SEVERITY_COUNT ? e->totals[severity] : 0;
}

size_t diag_limited_count(const DiagEngine *e) {
    return e ? e->limited : 0;
}

const Diagnostic *diag_get(const DiagEngine *e, size_t index) {
    return e && index < e->count ? &e->items[index].diagnostic : NULL;
}

const DiagSpan *diag_spans(const DiagEngine *e, size_t index, size_t *count) {
    const DiagRecord *r = e && index < e->count ? &e->items[index] : NULL;
    if (count) *count = r ? r->span_count : 0;
    return r ? r->spans : NULL;
}

size_t diag_parent(const DiagEngine *e, size_t index) {
    return e && index < e->count ? e->items[index].parent : SIZE_MAX;
}

size_t diag_first_note(const DiagEngine *e, size_t parent) {
    return e && parent < e->count ? e->items[parent].first_note : SIZE_MAX;
}

size_t diag_next_note(const DiagEngine *e, size_t index) {
    return e && index < e->count ? e->items[index].next_note : SIZE_MAX;
}

static bool valid_range(const DiagEngine *e, DiagRange r) {
    if (!r.file || r.file > e->source_count || r.end < r.start) return false;
    const DiagSource *s = e->sources[r.file - 1];
    return r.end <= s->length && source_boundary(s, r.start) && source_boundary(s, r.end);
}

static int range_order(DiagRange a, DiagRange b) {
    if (a.file != b.file) return a.file < b.file ? -1 : 1;
    if (a.start != b.start) return a.start < b.start ? -1 : 1;
    return (a.end > b.end) - (a.end < b.end);
}

static int edit_order(const void *a, const void *b) {
    const DiagFixIt *x = a, *y = b;
    int order = range_order(x->range, y->range);
    return order ? order : strcmp(x->replacement, y->replacement);
}

static int span_order(const void *a, const void *b) {
    const DiagSpan *x = a, *y = b;
    int order = range_order(x->range, y->range);
    if (order) return order;
    return strcmp(x->label ? x->label : "", y->label ? y->label : "");
}

/* Usually the lists already match. When their order differs, look up
 * each item in the sorted record and count occurrences at the first
 * matching position. Reuse the engine's scratch space for large lists. */
static bool same_elements(const void *recorded, const void *input, size_t count, size_t stride,
                          int (*compare)(const void *, const void *), size_t *scratch) {
    const unsigned char *a = recorded, *b = input;
    size_t first = 0;
    while (first < count && !compare(a + first * stride, b + first * stride)) ++first;
    if (first == count) return true;
    size_t local[DIAG_LOCAL_COUNTS];
    size_t *counts = count <= DIAG_LOCAL_COUNTS ? local : scratch;
    memset(counts + first, 0, (count - first) * sizeof(*counts));
    for (size_t i = first; i < count; ++i) {
        const void *key = b + i * stride;
        size_t lo = first, hi = count;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (compare(a + mid * stride, key) < 0) lo = mid + 1;
            else hi = mid;
        }
        if (lo == count || compare(a + lo * stride, key)) return false;
        ++counts[lo];
    }
    for (size_t i = first; i < count; ) {
        size_t end = i + 1;
        while (end < count && !compare(a + i * stride, a + end * stride)) ++end;
        if (counts[i] != end - i) return false;
        i = end;
    }
    return true;
}

static bool equal_record(const DiagRecord *x, const DiagRecord *y, size_t *scratch) {
    const Diagnostic *a = &x->diagnostic, *b = &y->diagnostic;
    return x->hash == y->hash && x->parent == y->parent && x->span_count == y->span_count &&
           a->code == b->code && a->severity == b->severity && !range_order(a->range, b->range) &&
           a->fixit_count == b->fixit_count && !strcmp(a->message, b->message) &&
           same_elements(a->fixits, b->fixits, a->fixit_count, sizeof(*a->fixits), edit_order, scratch) &&
           same_elements(x->spans, y->spans, x->span_count, sizeof(*x->spans), span_order, scratch);
}

static uint64_t hash_string(uint64_t h, const char *s) {
    while (*s) h = (h ^ (unsigned char)*s++) * UINT64_C(1099511628211);
    return h;
}

static uint64_t hash_range(uint64_t h, DiagRange range) {
    h = (h ^ range.file) * UINT64_C(1099511628211);
    h = (h ^ range.start) * UINT64_C(1099511628211);
    return (h ^ range.end) * UINT64_C(1099511628211);
}

/* Add unordered contributions for both lists. A fingerprint match is only
 * a candidate, never a substitute for checking the actual text and ranges. */
static uint64_t record_hash(const DiagRecord *record) {
    const Diagnostic *d = &record->diagnostic;
    uint64_t seed = UINT64_C(14695981039346656037);
    uint64_t h = seed ^ ((uint64_t)d->code << 3) ^ d->severity;
    h = hash_string(hash_range(h, d->range), d->message);
    h = (h ^ record->parent) * UINT64_C(1099511628211);
    for (size_t i = 0; i < d->fixit_count; i++)
        h += hash_string(hash_range(seed, d->fixits[i].range), d->fixits[i].replacement);
    h = (h ^ d->fixit_count) * UINT64_C(1099511628211);
    for (size_t i = 0; i < record->span_count; i++) {
        const DiagSpan *s = &record->spans[i];
        h += hash_string(hash_range(seed, s->range), s->label ? s->label : "");
    }
    h = (h ^ record->span_count) * UINT64_C(1099511628211);
    return h ^ (h >> 32);
}

static size_t diagnostic_slot(const DiagEngine *e, const DiagRecord *r) {
    size_t mask = e->slot_count - 1, slot = (size_t)r->hash & mask;
    while (e->slots[slot] && !equal_record(&e->items[e->slots[slot] - 1], r, e->match_counts))
        slot = (slot + 1) & mask;
    return slot;
}

static bool reserve_slots(DiagEngine *e) {
    if (e->count < e->slot_count / 2) return true;
    if (e->slot_count > SIZE_MAX / 2 / sizeof(*e->slots)) return false;
    size_t n = e->slot_count ? e->slot_count * 2 : 16;
    size_t *slots = calloc(n, sizeof(*slots));
    if (!slots) return false;
    for (size_t i = 0; i < e->count; i++) {
        size_t slot = (size_t)e->items[i].hash & (n - 1);
        while (slots[slot]) slot = (slot + 1) & (n - 1);
        slots[slot] = i + 1;
    }
    free(e->slots);
    e->slots = slots;
    e->slot_count = n;
    return true;
}

static bool add_text_bytes(size_t *bytes, const char *s) {
    size_t n = strlen(s);
    if (n >= SIZE_MAX - *bytes) return false;
    *bytes += n + 1;
    return true;
}

static bool record_size(const DiagEngine *e, const DiagRecord *r, size_t *bytes) {
    const Diagnostic *d = &r->diagnostic;
    if ((d->fixit_count && !d->fixits) || (r->span_count && !r->spans) ||
        d->fixit_count > SIZE_MAX / sizeof(DiagFixIt)) return false;
    *bytes = d->fixit_count * sizeof(DiagFixIt);
    if (r->span_count > (SIZE_MAX - *bytes) / sizeof(DiagSpan)) return false;
    *bytes += r->span_count * sizeof(DiagSpan);
    if (!add_text_bytes(bytes, d->message)) return false;
    for (size_t i = 0; i < d->fixit_count; i++) {
        const DiagFixIt *fix = &d->fixits[i];
        if (!fix->replacement || !valid_range(e, fix->range) ||
            !add_text_bytes(bytes, fix->replacement)) return false;
    }
    for (size_t i = 0; i < r->span_count; i++) {
        const DiagSpan *s = &r->spans[i];
        if (!valid_range(e, s->range) || (s->label && !add_text_bytes(bytes, s->label)))
            return false;
    }
    return true;
}

static const char *store_text(char **next, const char *s) {
    size_t n = strlen(s) + 1;
    char *out = *next;
    memcpy(out, s, n);
    *next += n;
    return out;
}

static DiagResult copy_record(DiagRecord *r, size_t bytes) {
    _Static_assert(sizeof(DiagFixIt) % _Alignof(DiagSpan) == 0, "misaligned span array");
    char *data = malloc(bytes);
    if (!data) return DIAG_NO_MEMORY;
    Diagnostic *d = &r->diagnostic;
    DiagFixIt *edits = (DiagFixIt *)data;
    DiagSpan *spans = (DiagSpan *)(data + d->fixit_count * sizeof(*edits));
    char *next = data + d->fixit_count * sizeof(*edits) + r->span_count * sizeof(*spans);
    if (d->fixit_count) memcpy(edits, d->fixits, d->fixit_count * sizeof(*edits));
    if (r->span_count) memcpy(spans, r->spans, r->span_count * sizeof(*spans));
    if (d->fixit_count > 1) qsort(edits, d->fixit_count, sizeof(*edits), edit_order);
    for (size_t i = 1; i < d->fixit_count; i++) {
        DiagRange prev = edits[i - 1].range, curr = edits[i].range;
        if (prev.file == curr.file && (prev.end > curr.start || prev.start == curr.start)) {
            free(data);
            return DIAG_INVALID;
        }
    }
    if (r->span_count > 1) qsort(spans, r->span_count, sizeof(*spans), span_order);
    d->message = store_text(&next, d->message);
    for (size_t i = 0; i < d->fixit_count; i++)
        edits[i].replacement = store_text(&next, edits[i].replacement);
    for (size_t i = 0; i < r->span_count; i++) {
        const char *s = spans[i].label;
        spans[i].label = s && *s ? store_text(&next, s) : NULL;
    }
    r->storage = data;
    r->spans = r->span_count ? spans : NULL;
    d->fixits = d->fixit_count ? edits : NULL;
    return DIAG_RECORDED;
}

DiagResult diag_push(DiagEngine *e, const Diagnostic *input, const DiagSpan *spans,
                     size_t span_count, size_t parent, size_t *index) {
    if (index) *index = SIZE_MAX;
    if (!e || !input || !valid_range(e, input->range)) return DIAG_INVALID;
    if (parent != SIZE_MAX && (parent >= e->count || input->severity != DIAG_NOTE ||
        e->items[parent].diagnostic.severity == DIAG_NOTE)) return DIAG_INVALID;
    DiagRecord r = {.diagnostic = *input, .spans = spans, .span_count = span_count,
                    .parent = parent, .first_note = SIZE_MAX, .last_note = SIZE_MAX,
                    .next_note = SIZE_MAX};
    Diagnostic *d = &r.diagnostic;
    DiagResult policy = emission_policy(e, d->code, &d->severity);
    if (policy == DIAG_SUPPRESSED || policy == DIAG_INVALID) return policy;
    if (!d->message) d->message = registry[d->code].message;
    size_t bytes = 0;
    if (!record_size(e, &r, &bytes)) return DIAG_INVALID;
    r.hash = record_hash(&r);
    size_t previous = e->slot_count;
    size_t slot = previous ? diagnostic_slot(e, &r) : 0;
    if (previous && e->slots[slot]) {
        if (index) *index = e->slots[slot] - 1;
        return DIAG_DUPLICATE;
    }
    if (policy == DIAG_LIMIT_REACHED) {
        if (e->limited != SIZE_MAX) ++e->limited;
        return policy;
    }

    /* Only committed records own payloads. Copy before growing the index so
     * callers may reuse a borrowed diagnostic or span as an input. */
    DiagResult copied = copy_record(&r, bytes);
    if (copied != DIAG_RECORDED) return copied;
    size_t needed = span_count > d->fixit_count ? span_count : d->fixit_count;
    if (needed > DIAG_LOCAL_COUNTS && needed > e->match_capacity) {
        void *counts = e->match_counts;
        if (!grow(&counts, &e->match_capacity, sizeof(*e->match_counts), needed)) {
            free(r.storage);
            return DIAG_NO_MEMORY;
        }
        e->match_counts = counts;
    }
    void *items = e->items;
    if (!reserve_slots(e) || !grow(&items, &e->capacity, sizeof(*e->items), e->count + 1)) {
        free(r.storage);
        return DIAG_NO_MEMORY;
    }
    e->items = items;
    if (previous != e->slot_count) slot = diagnostic_slot(e, &r);
    size_t id = e->count++;
    e->items[id] = r;
    e->slots[slot] = id + 1;
    ++e->totals[d->severity];
    if (parent != SIZE_MAX) {
        DiagRecord *p = &e->items[parent];
        if (p->last_note == SIZE_MAX) p->first_note = id;
        else e->items[p->last_note].next_note = id;
        p->last_note = id;
    }
    if (index) *index = id;
    return DIAG_RECORDED;
}

DiagResult diag_emit(DiagEngine *e, const Diagnostic *input) {
    return diag_push(e, input, NULL, 0, SIZE_MAX, NULL);
}

DiagResult diag_emit_spans(DiagEngine *e, const Diagnostic *input, const DiagSpan *spans, size_t count) {
    return diag_push(e, input, spans, count, SIZE_MAX, NULL);
}

DiagResult diag_emit_note(DiagEngine *e, size_t parent, const Diagnostic *note) {
    if (parent == SIZE_MAX) return DIAG_INVALID;
    return diag_push(e, note, NULL, 0, parent, NULL);
}

DiagResult diag_report(DiagEngine *e, DiagCode code, DiagRange range, const char *message) {
    const DiagDescriptor *desc = diag_descriptor(code);
    if (!desc) return DIAG_INVALID;
    Diagnostic d = {code, desc->severity, range, message, NULL, 0};
    return diag_emit(e, &d);
}

DiagResult diag_reportf(DiagEngine *e, DiagCode code, DiagRange range, const char *format, ...) {
    const DiagDescriptor *desc = diag_descriptor(code);
    if (!e || !desc || !format || !valid_range(e, range)) return DIAG_INVALID;
    DiagSeverity severity = desc->severity;
    DiagResult policy = emission_policy(e, code, &severity);
    if (policy == DIAG_SUPPRESSED) return policy;
    if (policy == DIAG_LIMIT_REACHED) {
        if (e->limited != SIZE_MAX) ++e->limited;
        return policy;
    }
    char local[256], *text = local;
    va_list args, copy;
    va_start(args, format);
    va_copy(copy, args);
    int n = vsnprintf(local, sizeof(local), format, args);
    va_end(args);
    if (n < 0) {
        va_end(copy);
        return DIAG_INVALID;
    }
    if ((size_t)n >= sizeof(local)) {
        text = malloc((size_t)n + 1);
        if (!text) {
            va_end(copy);
            return DIAG_NO_MEMORY;
        }
        if (vsnprintf(text, (size_t)n + 1, format, copy) != n) {
            va_end(copy);
            free(text);
            return DIAG_INVALID;
        }
    }
    va_end(copy);
    DiagResult result = diag_report(e, code, range, text);
    if (text != local) free(text);
    return result;
}

char *diag_apply_fixits(const DiagEngine *e, size_t index, DiagFile file, size_t *length) {
    if (length) *length = 0;
    const Diagnostic *d = diag_get(e, index);
    if (!d || !file || file > e->source_count) return NULL;
    const DiagSource *s = e->sources[file - 1];
    size_t size = s->length;
    for (size_t i = 0; i < d->fixit_count; i++) {
        const DiagFixIt *edit = &d->fixits[i];
        if (edit->range.file != file) continue;
        size -= edit->range.end - edit->range.start;
        size_t n = strlen(edit->replacement);
        if (n >= SIZE_MAX - size) return NULL;
        size += n;
    }
    char *result = malloc(size + 1);
    if (!result) return NULL;
    size_t pos = 0, used = 0;
    for (size_t i = 0; i < d->fixit_count; i++) {
        const DiagFixIt *edit = &d->fixits[i];
        if (edit->range.file != file) continue;
        size_t prefix = edit->range.start - pos;
        memcpy(result + used, s->text + pos, prefix);
        used += prefix;
        size_t n = strlen(edit->replacement);
        memcpy(result + used, edit->replacement, n);
        used += n;
        pos = edit->range.end;
    }
    memcpy(result + used, s->text + pos, s->length - pos);
    result[size] = 0;
    if (length) *length = size;
    return result;
}

/* OUTPUT FORMATS */

typedef struct DiagText {
    char *data;
    size_t len, cap;
    bool failed;
} DiagText;

static bool text_reserve(DiagText *out, size_t extra) {
    if (out->failed) return false;
    void *data = out->data;
    if (extra >= SIZE_MAX - out->len ||
        !grow(&data, &out->cap, 1, out->len + extra + 1)) {
        out->failed = true;
        return false;
    }
    out->data = data;
    return true;
}

static void text_bytes(DiagText *out, const char *data, size_t n) {
    if (!text_reserve(out, n)) return;
    memcpy(out->data + out->len, data, n);
    out->len += n;
}

static void text_append(DiagText *out, const char *s) {
    text_bytes(out, s, strlen(s));
}

static void text_repeat(DiagText *out, char c, size_t n) {
    if (!text_reserve(out, n)) return;
    memset(out->data + out->len, c, n);
    out->len += n;
}

static void text_format(DiagText *out, const char *format, ...) {
    if (out->failed) return;
    va_list args, copy;
    va_start(args, format);
    va_copy(copy, args);
    int n = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    if (n < 0) out->failed = true;
    else if (text_reserve(out, (size_t)n)) {
        int wrote = vsnprintf(out->data + out->len, (size_t)n + 1, format, args);
        if (wrote != n) out->failed = true;
        else out->len += (size_t)n;
    }
    va_end(args);
}

static bool bidi_control(uint32_t c) {
    return c == 0x61c || c == 0x200e || c == 0x200f ||
           (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069);
}

/* Keep each message on one line. Quoted strings also serve as the escaped
 * paths and replacements in machine-readable edit suggestions. */
static void text_string(DiagText *out, const char *s, bool quoted) {
    if (quoted) text_append(out, "\"");
    size_t left = strlen(s);
    while (left && !out->failed) {
        uint32_t c;
        size_t n = decode_utf8(s, left, &c);
        if (quoted && c == '"') text_append(out, "\\\"");
        else if (quoted && c == '\\') text_append(out, "\\\\");
        else if (c == '\n') text_append(out, "\\n");
        else if (c == '\r') text_append(out, "\\r");
        else if (c == '\t') text_append(out, "\\t");
        else if (c < 32 || (c >= 127 && c <= 159) || c == 0x2028 || c == 0x2029 || bidi_control(c))
            text_format(out, "\\u%04x", (unsigned)c);
        else if (c == 0xfffd) text_append(out, "\xef\xbf\xbd");
        else text_bytes(out, s, n);
        s += n;
        left -= n;
    }
    if (quoted) text_append(out, "\"");
}

static void json_range(DiagText *out, const DiagEngine *engine, DiagRange range) {
    DiagLocation loc, end;
    if (!diag_locate(engine, range.file, range.start, &loc) ||
        !diag_locate(engine, range.file, range.end, &end)) {
        out->failed = true;
        return;
    }
    text_append(out, "\"file\":");
    text_string(out, diag_path(engine, range.file), true);
    text_format(out, ",\"line\":%zu,\"column\":%zu,\"byte_column\":%zu,"
                     "\"display_column\":%zu,\"start\":%zu,\"end\":%zu,"
                     "\"end_line\":%zu,\"end_column\":%zu,\"end_byte_column\":%zu,"
                     "\"end_display_column\":%zu",
                loc.line, loc.column, loc.byte_column, loc.display_column, range.start, range.end,
                end.line, end.column, end.byte_column, end.display_column);
}

static void render_json(DiagText *out, const DiagEngine *engine, size_t index) {
    const Diagnostic *d = diag_get(engine, index);
    const DiagDescriptor *desc = diag_descriptor(d->code);
    text_append(out, "{\"code\":");
    text_string(out, desc->id, true);
    text_append(out, ",\"category\":");
    text_string(out, desc->category, true);
    text_append(out, ",\"severity\":");
    text_string(out, diag_severity_name(d->severity), true);
    text_append(out, ",\"message\":");
    text_string(out, d->message ? d->message : desc->message, true);
    text_append(out, ",");
    json_range(out, engine, d->range);
    text_append(out, ",\"fixits\":[");
    for (size_t i = 0; i < d->fixit_count && !out->failed; i++) {
        const DiagFixIt *fix = &d->fixits[i];
        if (i) text_append(out, ",");
        text_append(out, "{\"file\":");
        text_string(out, diag_path(engine, fix->range.file), true);
        text_format(out, ",\"start\":%zu,\"end\":%zu,\"replacement\":",
                    fix->range.start, fix->range.end);
        text_string(out, fix->replacement, true);
        text_append(out, "}");
    }
    text_append(out, "]");
    size_t count;
    const DiagSpan *spans = diag_spans(engine, index, &count);
    if (count) {
        text_append(out, ",\"spans\":[");
        for (size_t i = 0; i < count && !out->failed; i++) {
            text_append(out, i ? ",{" : "{");
            json_range(out, engine, spans[i].range);
            if (spans[i].label) {
                text_append(out, ",\"label\":");
                text_string(out, spans[i].label, true);
            }
            text_append(out, "}");
        }
        text_append(out, "]");
    }
    size_t parent = diag_parent(engine, index);
    if (parent != SIZE_MAX) text_format(out, ",\"parent\":%zu", parent);
    size_t first = diag_first_note(engine, index);
    if (first != SIZE_MAX) {
        text_append(out, ",\"notes\":[");
        for (size_t note = first; note != SIZE_MAX && !out->failed; note = diag_next_note(engine, note))
            text_format(out, "%s%zu", note == first ? "" : ",", note);
        text_append(out, "]");
    }
    text_append(out, "}");
}

/* One row per visible line of a range. The primary file sorts first.
 * Collapsing long interiors bounds the work independently of source size. */
typedef struct RenderRow {
    DiagFile file, group;
    size_t line, offset, start, stop, order;
    const char *label;
} RenderRow;

enum { MAX_RANGE_ROWS = 4 };

static bool append_rows(const DiagEngine *engine, DiagFile primary, DiagRange range,
                        const char *label, size_t order, RenderRow *rows, size_t *count) {
    DiagLocation start, end;
    if (!diag_locate(engine, range.file, range.start, &start) ||
        !diag_locate(engine, range.file, range.end, &end)) return false;
    const DiagSource *source = source_for_file(engine, range.file);
    size_t last = end.line;
    if (last > start.line && end.byte_column == 1) last--;
    for (size_t line = start.line;; line++) {
        bool first = line == start.line;
        size_t offset = source->starts[line - 1] + (first ? start.byte_column - 1 : 0);
        rows[(*count)++] = (RenderRow) {
            range.file, range.file == primary ? 0 : range.file, line, offset,
            first ? start.display_column - 1 : 0,
            line == end.line ? end.display_column - 1 : SIZE_MAX, order,
            first ? label : NULL
        };
        if (line == last) break;
        if (last - line >= MAX_RANGE_ROWS) line = last - 1;
    }
    return true;
}

static int compare_rows(const void *a, const void *b) {
    const RenderRow *x = a, *y = b;
    if (x->group != y->group) return x->group < y->group ? -1 : 1;
    if (x->line != y->line) return x->line < y->line ? -1 : 1;
    if (x->offset != y->offset) return x->offset < y->offset ? -1 : 1;
    return (x->order > y->order) - (x->order < y->order);
}

static void render_gutter(DiagText *out, int width, size_t line, bool color) {
    if (!width) return;
    if (color) text_append(out, "\033[36m");
    if (line) text_format(out, "%*zu | ", width, line);
    else text_format(out, "%*s | ", width, "");
    if (color) text_append(out, "\033[0m");
}

/* Clip long lines to a window around the first pending marker. Keep
 * absolute display coordinates for tabs and the original cluster state. */
static size_t render_window(DiagText *out, const DiagEngine *engine, const RenderRow *rows,
                            size_t count, int gutter, bool color) {
    const RenderRow *row = &rows[0];
    const DiagSource *s = source_for_file(engine, row->file);
    size_t start = s->starts[row->line - 1], len;
    const char *line = diag_line(engine, row->file, row->line, &len);
    size_t end = start + len;
    unsigned tabs = engine->options.tab_width;
    ColumnPoint point = {.offset = start};
    if (row->start > 120 || row->offset - start > 2048) {
        if (row->offset - start > 256)
            point = column_at(engine, s, start, row->offset - 256);
        while (point.offset < row->offset) {
            if (row->start - point.display <= 60) {
                /* Omit the rest of a clipped cluster, so its modifiers
                 * cannot attach to the ellipsis or shift the caret. */
                uint32_t c;
                decode_utf8(s->text + point.offset, end - point.offset, &c);
                unsigned char state = point.emoji;
                if (display_width(c, point.display, tabs, &state) &&
                    c != 0xfe0f && c != 0x20e3 && !(c >= 0x1f3fb && c <= 0x1f3ff)) break;
            }
            if (!advance_column(s, &point, tabs, row->offset)) {
                out->failed = true;
                return 1;
            }
        }
    }
    size_t first = point.offset, left = point.display, right = left;
    render_gutter(out, gutter, row->line, color);
    if (first > start) text_append(out, "...");
    size_t pos = first;
    while (pos < end && !out->failed) {
        uint32_t c;
        size_t n = decode_utf8(line + (pos - start), end - pos, &c);
        size_t width = display_width(c, right, tabs, &point.emoji);
        if (width > 200 - (right - left) || (pos - first >= 2048 && pos >= row->offset)) break;
        if (c == '\t') text_repeat(out, ' ', width);
        else if (c < 32 || (c >= 127 && c <= 159) || c == 0xfffd || c == 0x2028 || c == 0x2029)
            text_append(out, "\xef\xbf\xbd");
        else if (!bidi_control(c)) text_bytes(out, s->text + pos, n);
        right += width;
        pos += n;
    }
    if (pos < end) text_append(out, "...");
    text_append(out, "\n");

    /* Give overlapping labels separate rows. A marker beyond this window
     * starts a new one, even on a line made entirely of combining marks. */
    size_t i = 0;
    do {
        const RenderRow *mark = &rows[i];
        size_t stop = mark->stop < right ? mark->stop : right;
        render_gutter(out, gutter, 0, color);
        text_repeat(out, ' ', mark->start - left + (first > start ? 3 : 0));
        if (color) text_append(out, mark->order ? "\033[1;36m" : "\033[1;32m");
        text_append(out, mark->order ? "~" : "^");
        if (stop > mark->start + 1) text_repeat(out, '~', stop - mark->start - 1);
        if (mark->label && *mark->label) {
            text_append(out, " ");
            text_string(out, mark->label, false);
        }
        if (color) text_append(out, "\033[0m");
        text_append(out, "\n");
        i++;
    } while (i < count && rows[i].file == row->file && rows[i].line == row->line &&
             (rows[i].offset < pos || pos == end) && !out->failed);
    return i;
}

static void render_snippet(DiagText *out, const DiagEngine *engine, DiagRange range,
                           const DiagSpan *spans, size_t count, bool color) {
    RenderRow local[MAX_RANGE_ROWS * 2], *rows = local;
    if (count >= SIZE_MAX / sizeof(*rows) / MAX_RANGE_ROWS) {
        out->failed = true;
        return;
    }
    if (count > 1) rows = malloc((count + 1) * MAX_RANGE_ROWS * sizeof(*rows));
    size_t n = 0;
    if (!rows || !append_rows(engine, range.file, range, NULL, 0, rows, &n)) out->failed = true;
    for (size_t i = 0; i < count && !out->failed; i++) {
        if (!append_rows(engine, range.file, spans[i].range, spans[i].label, i + 1, rows, &n))
            out->failed = true;
    }
    int gutter = 0;
    if (n > 1 && !out->failed) {
        qsort(rows, n, sizeof(*rows), compare_rows);
        size_t max_line = 0;
        for (size_t i = 0; i < n; i++) if (rows[i].line > max_line) max_line = rows[i].line;
        for (; max_line; max_line /= 10) gutter++;
    }
    for (size_t i = 0; i < n && !out->failed;) {
        const RenderRow *row = &rows[i];
        if (i && row->file != rows[i - 1].file) {
            DiagLocation loc;
            if (!diag_locate(engine, row->file, row->offset, &loc)) {
                out->failed = true;
                break;
            }
            if (color) text_append(out, "\033[1;36m");
            text_append(out, "--> ");
            text_string(out, diag_path(engine, row->file), false);
            text_format(out, ":%zu:%zu", loc.line, loc.column);
            if (color) text_append(out, "\033[0m");
            text_append(out, "\n");
        } else if (i && row->line - rows[i - 1].line > 1) {
            render_gutter(out, gutter, 0, color);
            text_append(out, "...\n");
        }
        i += render_window(out, engine, row, n - i, gutter, color);
    }
    if (rows != local) free(rows);
}

static void render_edit(DiagText *out, const DiagEngine *engine, const DiagFixIt *fix,
                        DiagFormat format) {
    DiagRange r = fix->range;
    DiagLocation start, end;
    if (!diag_locate(engine, r.file, r.start, &start) ||
        !diag_locate(engine, r.file, r.end, &end)) {
        out->failed = true;
        return;
    }
    if (format == DIAG_EDITOR) {
        text_append(out, "fix-it:");
        text_string(out, diag_path(engine, r.file), true);
        text_format(out, ":{%zu:%zu-%zu:%zu}:", start.line, start.byte_column, end.line, end.byte_column);
        text_string(out, fix->replacement, true);
    } else {
        if (format == DIAG_COLOR) text_append(out, "\033[1;32m");
        text_append(out, "fix-it: ");
        if (format == DIAG_COLOR) text_append(out, "\033[0m");
        text_string(out, diag_path(engine, r.file), false);
        text_format(out, ":%zu:%zu", start.line, start.column);
        if (r.start == r.end) text_append(out, ": insert ");
        else text_format(out, "-%zu:%zu: %s", end.line, end.column,
                         *fix->replacement ? "replace with " : "remove");
        if (r.start == r.end || *fix->replacement) text_string(out, fix->replacement, true);
    }
    text_append(out, "\n");
}

static void render_text(DiagText *out, const DiagEngine *engine, size_t index, DiagFormat format) {
    static const char *const colors[DIAG_SEVERITY_COUNT] = {
        "\033[1;31m", "\033[1;33m", "\033[1;36m", "\033[1;35m"
    };
    const Diagnostic *d = diag_get(engine, index);
    const DiagDescriptor *desc = diag_descriptor(d->code);
    DiagLocation loc;
    if (!diag_locate(engine, d->range.file, d->range.start, &loc)) {
        out->failed = true;
        return;
    }
    bool color = format == DIAG_COLOR, editor = format == DIAG_EDITOR;
    if (color) text_append(out, "\033[1m");
    text_string(out, diag_path(engine, d->range.file), false);
    text_format(out, ":%zu:%zu: ", loc.line, editor ? loc.byte_column : loc.column);
    if (color) text_append(out, colors[d->severity]);
    text_append(out, diag_severity_name(d->severity));
    text_append(out, ": ");
    if (color) text_append(out, "\033[0;1m");
    text_string(out, d->message ? d->message : desc->message, false);
    if (color) text_append(out, "\033[0m");
    text_format(out, " [%s]\n", desc->id);

    size_t count;
    const DiagSpan *spans = diag_spans(engine, index, &count);
    if (!editor) render_snippet(out, engine, d->range, spans, count, color);
    else for (size_t i = 0; i < count && !out->failed; i++) {
        DiagRange range = spans[i].range;
        if (!diag_locate(engine, range.file, range.start, &loc)) {
            out->failed = true;
            break;
        }
        text_string(out, diag_path(engine, range.file), false);
        text_format(out, ":%zu:%zu: note: ", loc.line, loc.byte_column);
        text_string(out, spans[i].label ? spans[i].label : "related location", false);
        text_append(out, "\n");
    }
    for (size_t j = 0; j < d->fixit_count && !out->failed; j++)
        render_edit(out, engine, &d->fixits[j], format);
}

char *diag_render(const DiagEngine *engine, DiagFormat format, size_t *length) {
    if (length) *length = 0;
    if (!engine || (unsigned)format > DIAG_AUTO) return NULL;
    DiagText out = {0};
    if (format == DIAG_JSON) text_append(&out, "[");
    size_t count = diag_count(engine);
    for (size_t i = 0; i < count && !out.failed; i++) {
        if (format == DIAG_JSON) {
            if (i) text_append(&out, ",");
            render_json(&out, engine, i);
        } else if (diag_parent(engine, i) == SIZE_MAX) {
            render_text(&out, engine, i, format);
            for (size_t j = diag_first_note(engine, i); j != SIZE_MAX && !out.failed;
                 j = diag_next_note(engine, j))
                render_text(&out, engine, j, format);
        }
    }
    if (format == DIAG_JSON) text_append(&out, "]");
    else if (diag_limited_count(engine))
        text_format(&out, "error: diagnostic limit reached (%zu suppressed)\n", diag_limited_count(engine));
    if (!text_reserve(&out, 0)) {
        free(out.data);
        return NULL;
    }
    out.data[out.len] = '\0';
    if (length) *length = out.len;
    return out.data;
}

bool diag_print(const DiagEngine *engine, DiagFormat format, FILE *stream) {
    if (!engine || !stream) return false;
    if (format == DIAG_AUTO)
        format = !getenv("NO_COLOR") && isatty(fileno(stream)) ? DIAG_COLOR : DIAG_PLAIN;
    size_t len;
    char *s = diag_render(engine, format, &len);
    if (!s) return false;
    bool ok = fwrite(s, 1, len, stream) == len && !ferror(stream);
    free(s);
    return ok;
}

/* Serialized diagnostics v2. Bit fields are appended least significant bit
 * first. Subblock lengths count whole 32-bit words after the length field. */
typedef struct DiaWriter {
    const DiagEngine *engine;
    unsigned char *data;
    size_t length, capacity;
    uint32_t pending;
    unsigned used;
    uint32_t *files, file_count;
    size_t file_cap;
    bool failed;
} DiaWriter;

static void dia_store(unsigned char *p, uint32_t word) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (unsigned char)(word >> (8 * i));
}

static unsigned char *dia_extend(DiaWriter *w, size_t n) {
    void *data = w->data;
    if (w->failed || n > SIZE_MAX - w->length ||
        !grow(&data, &w->capacity, 1, w->length + n)) {
        w->failed = true;
        return NULL;
    }
    w->data = data;
    unsigned char *p = w->data + w->length;
    w->length += n;
    return p;
}

static void dia_bits(DiaWriter *w, unsigned width, uint32_t value) {
    uint64_t bits = w->pending | ((uint64_t)value << w->used);
    w->used += width;
    if (w->used >= 32) {
        unsigned char *p = dia_extend(w, 4);
        if (p) dia_store(p, (uint32_t)bits);
        bits >>= 32;
        w->used -= 32;
    }
    w->pending = (uint32_t)bits;
}

static void dia_vbr(DiaWriter *w, unsigned width, uint32_t value) {
    uint32_t more = 1u << (width - 1);
    while (value >= more) {
        dia_bits(w, width, (value & (more - 1)) | more);
        value >>= width - 1;
    }
    dia_bits(w, width, value);
}

static void dia_align(DiaWriter *w) {
    if (w->used) dia_bits(w, 32 - w->used, 0);
}

static size_t dia_begin(DiaWriter *w, unsigned parent_width, unsigned block, unsigned width) {
    dia_bits(w, parent_width, 1);
    dia_vbr(w, 8, block);
    dia_vbr(w, 4, width);
    dia_align(w);
    size_t pos = w->length;
    dia_bits(w, 32, 0);
    return pos;
}

static void dia_end(DiaWriter *w, unsigned width, size_t pos) {
    dia_bits(w, width, 0);
    dia_align(w);
    if (w->failed) return;
    size_t words = (w->length - pos - 4) / 4;
    if (words > UINT32_MAX) w->failed = true;
    else dia_store(w->data + pos, (uint32_t)words);
}

static void dia_name(DiaWriter *w, unsigned code, unsigned id, const char *name) {
    dia_bits(w, 2, 3);
    dia_vbr(w, 6, code);
    dia_vbr(w, 6, (uint32_t)strlen(name) + (id != 0));
    if (id) dia_vbr(w, 6, id);
    while (*name) dia_vbr(w, 6, (unsigned char)*name++);
}

/* Abbreviation operand widths are positive for fixed fields, negative for
 * variable bit rate fields, and zero for an aligned, length-prefixed blob. */
static void dia_abbrev(DiaWriter *w, unsigned id, const int *fields, unsigned count) {
    dia_bits(w, 2, 2);
    dia_vbr(w, 5, count + 1);
    dia_bits(w, 1, 1);
    dia_vbr(w, 8, id);
    for (unsigned i = 0; i < count; ++i) {
        int width = fields[i];
        dia_bits(w, 1, 0);
        dia_bits(w, 3, width == 0 ? 5 : width < 0 ? 2 : 1);
        if (width) dia_vbr(w, 5, (unsigned)abs(width));
    }
}

static void dia_header(DiaWriter *w) {
    unsigned char *magic = dia_extend(w, 4);
    if (!magic) return;
    memcpy(magic, "DIAG", 4);
    size_t block = dia_begin(w, 2, 0, 2);
    dia_name(w, 1, 8, "");
    dia_name(w, 2, 0, "Meta");
    dia_name(w, 3, 1, "Version");
    dia_name(w, 1, 8, "");
    dia_abbrev(w, 1, (int[]){32}, 1);
    dia_name(w, 1, 9, "");
    dia_name(w, 2, 0, "Diag");
    dia_name(w, 3, 2, "DiagInfo");
    dia_name(w, 3, 3, "SrcRange");
    dia_name(w, 3, 5, "CatName");
    dia_name(w, 3, 4, "DiagFlag");
    dia_name(w, 3, 6, "FileName");
    dia_name(w, 3, 7, "FixIt");
    dia_name(w, 3, 8, "SourceFileContents");
    dia_name(w, 1, 9, "");
    dia_abbrev(w, 2, (int[]){3, -5, 32, 32, 32, 10, 10, 16, 0}, 9);
    dia_abbrev(w, 5, (int[]){16, 8, 0}, 3);
    dia_abbrev(w, 3, (int[]){-5, 32, 32, 32, -5, 32, 32, 32}, 8);
    dia_abbrev(w, 4, (int[]){10, 16, 0}, 3);
    dia_abbrev(w, 6, (int[]){-5, 32, 32, 16, 0}, 5);
    dia_abbrev(w, 7, (int[]){-5, 32, 32, 32, -5, 32, 32, 32, 16, 0}, 10);
    dia_abbrev(w, 8, (int[]){-5, -5, 32, 32, 32, -5, 32, 32, 32, -16, 0}, 11);
    dia_end(w, 2, block);
    block = dia_begin(w, 2, 8, 3);
    dia_bits(w, 3, 4);
    dia_bits(w, 32, 2);
    dia_end(w, 3, block);
}

/* The fixed length is just the low 16 bits. The following VBR length
 * describes the complete blob, including long messages and replacements. */
static bool dia_blob(DiaWriter *w, const char *text) {
    size_t size = strlen(text);
    if (size > UINT32_MAX || size > SIZE_MAX - 3) return false;
    dia_bits(w, 16, (uint16_t)size);
    dia_vbr(w, 6, (uint32_t)size);
    dia_align(w);
    size_t padded = (size + 3) & ~(size_t)3;
    unsigned char *p = dia_extend(w, padded);
    if (!p) return false;
    memcpy(p, text, size);
    memset(p + size, 0, padded - size);
    return true;
}

/* File numbers are assigned on first reference, including references from
 * fix-its or notes in a different file. A file record precedes its first use. */
static uint32_t dia_file(DiaWriter *w, DiagFile file) {
    const char *path = diag_path(w->engine, file);
    if (!path || !file) return 0;
    if (file > w->file_cap) {
        size_t old = w->file_cap;
        void *files = w->files;
        if (!grow(&files, &w->file_cap, sizeof(*w->files), file)) return 0;
        w->files = files;
        memset(w->files + old, 0, (w->file_cap - old) * sizeof(*w->files));
    }
    if (!w->files[file - 1]) {
        uint32_t id = ++w->file_count;
        dia_bits(w, 4, 8);
        dia_vbr(w, 5, id);
        dia_bits(w, 32, 0); /* size and modification time are unspecified */
        dia_bits(w, 32, 0);
        if (!dia_blob(w, path)) return 0;
        w->files[file - 1] = id;
    }
    return w->files[file - 1];
}

static bool dia_location(DiaWriter *w, DiagFile file, size_t offset) {
    DiagLocation loc;
    if (offset > UINT32_MAX || !diag_locate(w->engine, file, offset, &loc) ||
        loc.line > UINT32_MAX || loc.byte_column > UINT32_MAX) return false;
    dia_vbr(w, 5, w->files[file - 1]);
    dia_bits(w, 32, (uint32_t)loc.line);
    dia_bits(w, 32, (uint32_t)loc.byte_column);
    dia_bits(w, 32, (uint32_t)offset);
    return !w->failed;
}

static bool dia_range(DiaWriter *w, DiagRange range, const char *replacement) {
    if (!dia_file(w, range.file)) return false;
    dia_bits(w, 4, replacement ? 9 : 6);
    return dia_location(w, range.file, range.start) && dia_location(w, range.file, range.end) &&
           (!replacement || dia_blob(w, replacement));
}

static bool dia_diagnostic(DiaWriter *w, size_t index, bool child) {
    static const uint32_t severity[] = {
        [DIAG_ERROR] = 3, [DIAG_WARNING] = 2, [DIAG_NOTE] = 1, [DIAG_REMARK] = 5
    };
    const Diagnostic *d = diag_get(w->engine, index);
    if (!d || (unsigned)d->severity >= DIAG_SEVERITY_COUNT) return false;
    size_t pos = dia_begin(w, child ? 4 : 2, 9, 4);
    if (!dia_file(w, d->range.file)) return false;
    dia_bits(w, 4, 4);
    dia_bits(w, 3, severity[d->severity]);
    if (!dia_location(w, d->range.file, d->range.start)) return false;
    dia_bits(w, 10, 0); /* no serialized category or diagnostic flag */
    dia_bits(w, 10, 0);
    if (!dia_blob(w, d->message ? d->message : diag_descriptor(d->code)->message)) return false;
    if (d->range.start != d->range.end && !dia_range(w, d->range, NULL)) return false;
    size_t count = 0;
    /* The wire format has ranges but no separate span labels. */
    const DiagSpan *spans = diag_spans(w->engine, index, &count);
    for (size_t i = 0; i < count; ++i)
        if (!dia_range(w, spans[i].range, NULL)) return false;
    for (size_t i = 0; i < d->fixit_count; ++i)
        if (!dia_range(w, d->fixits[i].range, d->fixits[i].replacement)) return false;
    if (!child) {
        for (size_t i = diag_first_note(w->engine, index); i != SIZE_MAX;
             i = diag_next_note(w->engine, i))
            if (!dia_diagnostic(w, i, true)) return false;
    }
    dia_end(w, 4, pos);
    return !w->failed;
}

unsigned char *diag_serialize(const DiagEngine *engine, size_t *length) {
    if (length) *length = 0;
    if (!engine) return NULL;
    DiaWriter w = {.engine = engine};
    dia_header(&w);
    size_t count = diag_count(engine);
    for (size_t i = 0; i < count && !w.failed; ++i) {
        if (diag_parent(engine, i) == SIZE_MAX && !dia_diagnostic(&w, i, false))
            w.failed = true;
    }
    free(w.files);
    if (w.failed) {
        free(w.data);
        return NULL;
    }
    if (length) *length = w.length;
    return w.data;
}

bool diag_write_dia(const DiagEngine *engine, const char *path) {
    if (!path || !path[strspn(path, " \t\n\r\v\f")]) return false;
    size_t length;
    unsigned char *bytes = diag_serialize(engine, &length);
    if (!bytes) return false;
    FILE *file = fopen(path, "wb");
    bool ok = file && fwrite(bytes, 1, length, file) == length && !ferror(file);
    if (file && fclose(file)) ok = false;
    free(bytes);
    return ok;
}
