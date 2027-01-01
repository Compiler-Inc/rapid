#include "../compiler/debug_info.h"

static unsigned checks, failures;
#define CHECK(expr) do { \
    ++checks; \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++failures; \
    } \
} while (0)

static const MeSec *section(const MeBuilder *m, const char *name) {
    for (int i = 0; i < m->nsecs; ++i) {
        const MeSec *s = &m->secs[i];
        if (!strcmp(s->segname, "__DWARF") && !strcmp(s->sectname, name)) {
            CHECK((s->flags & S_ATTR_DEBUG) && s->data && s->len);
            return s;
        }
    }
    return NULL;
}

static bool contains(const MeSec *s, const void *bytes, size_t n) {
    if (s && s->data && s->len >= n)
        for (size_t i = 0; i <= s->len - n; ++i)
            if (!memcmp(s->data + i, bytes, n)) return true;
    return false;
}

static uint64_t number(const uint8_t *p, unsigned width) {
    uint64_t value = 0;
    while (width) value = value * 256 + p[--width];
    return value;
}

static void check_relocs(const MeSec *s, int text) {
    CHECK(s->nrels && s->rels);
    for (size_t i = 0; i < s->nrels; ++i) {
        const struct relocation_info *r = &s->rels[i];
        CHECK(!r->r_extern && !r->r_pcrel && r->r_symbolnum == (unsigned)text + 1);
        CHECK(r->r_type == ARM64_RELOC_UNSIGNED && r->r_length == 3);
        CHECK(r->r_address >= 0 && (size_t)r->r_address <= s->len - 8);
    }
}

static uint64_t leb(const uint8_t **p, const uint8_t *end, bool sign) {
    uint64_t value = 0;
    for (unsigned shift = 0; *p < end && shift < 64; shift += 7) {
        unsigned b = *(*p)++;
        value |= (uint64_t)(b & 127) << shift;
        if (b < 128) {
            if (sign && (b & 64) && shift < 57) value |= UINT64_MAX << (shift + 7);
            return value;
        }
    }
    CHECK(false);
    return 0;
}

/* Read back the line program independently, including resets and gaps. */
static bool check_lines(const MeSec *s) {
    static const DebugLine expected[] = {
        {0x10, 0, 10, 3, 0}, {0x14, 0, 12, 7, DEBUG_LINE_BODY}, {0x18, 1, 40, 9, DEBUG_LINE_CONTINUES}, {0x1c, 0, 13, 1, 0},
        {0x24, 1, 73, 0, 0}
    };
    const uint8_t *d = s->data, *end = d + s->len;
    if (s->len < 18 || d[6] != 8 || d[7] || d[13] != 1 || !d[16] || !d[17]) return false;
    uint64_t header = number(d + 8, 4);
    if (header < 6 || header > s->len - 12) return false;
    const uint8_t *p = d + 12 + header;
    uint64_t pc = 0, file = 1, line = 1, col = 0;
    unsigned rows = 0, ends = 0, flags = 0;
    while (p < end) {
        unsigned op = *p++;
        if (!op) {
            uint64_t len = leb(&p, end, false);
            if (!len || len > (uint64_t)(end - p)) return false;
            if (*p == 1) {
                if (pc == 0x20) ends |= 1;
                else if (pc == 0x2c) ends |= 2;
                else return false;
                pc = col = 0;
                line = file = 1;
                flags = 0;
            } else if (*p == 2 && len == 9) pc = number(p + 1, 8);
            p += len;
            continue;
        }
        if (op >= d[17]) {
            op -= d[17];
            pc += d[12] * (op / d[16]);
            line += (int8_t)d[15] + (int)(op % d[16]);
        } else if (op != 1) {
            switch (op) {
                case 2: pc += d[12] * leb(&p, end, false); break;
                case 3: line += leb(&p, end, true); break;
                case 4: file = leb(&p, end, false); break;
                case 5: col = leb(&p, end, false); break;
                case 6: flags ^= DEBUG_LINE_CONTINUES; break;
                case 10: flags |= DEBUG_LINE_BODY; break;
                case 7: case 11: break;
                case 8: pc += d[12] * ((255 - d[17]) / d[16]); break;
                case 9: if (end - p < 2) return false;
                        pc += number(p, 2); p += 2; break;
                default: return false;
            }
            continue;
        }
        size_t i = 0;
        while (i < sizeof(expected) / sizeof(*expected) && expected[i].offset != pc) ++i;
        if (i == sizeof(expected) / sizeof(*expected) || file != expected[i].file ||
            line != expected[i].line || col != expected[i].column || flags != expected[i].flags) return false;
        flags &= DEBUG_LINE_CONTINUES;
        rows |= 1u << i;
    }
    return rows == 31 && ends == 3;
}

static void check_sections(const MeBuilder *m, int text) {
    const MeSec *info = section(m, "__debug_info"), *line = section(m, "__debug_line");
    const MeSec *abbr = section(m, "__debug_abbrev"), *str = section(m, "__debug_str");
    const MeSec *paths = section(m, "__debug_line_str");
    CHECK(contains(paths, "/src", sizeof("/src")));
    CHECK(contains(paths, "Walk.swift", sizeof("Walk.swift")));
    CHECK(contains(paths, "Node.swift", sizeof("Node.swift")));
    CHECK(abbr && abbr->len && !abbr->data[abbr->len - 1]);
    CHECK(str && info && info->len > 12 && line && line->len > 12);
    if (!info || !line || info->len <= 12 || line->len <= 12) return;
    CHECK(number(info->data, 4) == info->len - 4 && number(info->data + 4, 2) == 5);
    CHECK(info->data[6] == 1 && info->data[7] == 8 && !number(info->data + 8, 4));
    CHECK(number(line->data, 4) == line->len - 4 && number(line->data + 4, 2) == 5);
    check_relocs(info, text);
    check_relocs(line, text);
    CHECK(check_lines(line));
    const MeSec *addresses = section(m, "__debug_addr");
    const MeSec *ranges = section(m, "__debug_ranges");
    const MeSec *lists = section(m, "__debug_rnglists");
    CHECK(addresses && addresses->len == 24 && number(addresses->data, 4) == 20);
    CHECK(ranges && ranges->len == 48);
    CHECK(lists && lists->len == 19 && number(lists->data, 4) == 15);
    if (addresses && addresses->len == 24) {
        check_relocs(addresses, text);
        CHECK(number(addresses->data + 8, 8) == 0x10);
        CHECK(number(addresses->data + 16, 8) == 0x24);
    }
    if (ranges && ranges->len == 48) {
        check_relocs(ranges, text);
        static const uint64_t bounds[] = {0x10, 0x20, 0x24, 0x2c, 0, 0};
        for (size_t i = 0; i < 6; i++) CHECK(number(ranges->data + i * 8, 8) == bounds[i]);
    }
    /* Two DW_RLE_startx_length entries, followed by DW_RLE_end_of_list. */
    static const uint8_t entries[] = {3, 0, 16, 3, 1, 8, 0};
    CHECK(lists && lists->len >= 19 && !memcmp(lists->data + 12, entries, sizeof(entries)));
    const char *names[] = {"Node", "next", "value", "walk", "_walk", "finish", "head", "cursor"};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        size_t n = strlen(names[i]) + 1;
        CHECK(contains(str, names[i], n) || contains(info, names[i], n));
    }
    /* DW_OP_reg0 or regx(0), and fbreg(-16) or breg29(-16). */
    CHECK(contains(info, "\x01\x50", 2) || contains(info, "\x02\x90\x00", 3));
    CHECK(contains(info, "\x02\x91\x70", 3) || contains(info, "\x02\x8d\x70", 3));
}

static uint64_t contents(const MeBuilder *m) {
    uint64_t sum = 0;
    for (int i = 0; i < m->nsecs; ++i) {
        const MeSec *s = &m->secs[i];
        for (size_t j = 0; j < s->len; ++j) sum = sum * 131 + s->data[j];
        for (size_t j = 0; j < s->nrels * sizeof(*s->rels); ++j)
            sum = sum * 131 + ((const uint8_t *)s->rels)[j];
    }
    return sum;
}

static bool rejected(MeBuilder *m, int text, const DebugUnit *u) {
    MeBuilder before;
    memcpy(&before, m, sizeof(before));
    uint64_t data = contents(m);
    return !debug_info_emit(m, text, u) && !memcmp(&before, m, sizeof(before)) && data == contents(m);
}

int main(int argc, char **argv) {
    if (argc > 2) {
        fprintf(stderr, "usage: %s [output.o]\n", argv[0]);
        return 2;
    }
    const char *files[] = {"Walk.swift", "Node.swift"};
    DebugField fields[] = {{"value", 3, 0}, {"next", 2, 8}};
    DebugType types[] = {
        {.kind = DEBUG_STRUCT, .name = "Node", .byte_size = 16, .fields = fields, .field_count = 2},
        {.kind = DEBUG_POINTER, .target = 1, .byte_size = 8},
        {.kind = DEBUG_BASE, .name = "Int", .byte_size = 8, .encoding = DEBUG_SIGNED}
    };
    DebugVariable vars[] = {
        {"head", 2, 0, 10, true, DEBUG_REGISTER, 0},
        {"cursor", 1, 0, 12, false, DEBUG_FRAME_OFFSET, -16}
    };
    DebugLine rows[] = {{0, 0, 10, 3, 0}, {4, 0, 12, 7, DEBUG_LINE_BODY}, {8, 1, 40, 9, DEBUG_LINE_CONTINUES},
                        {12, 0, 13, 1, 0}};
    DebugFunction funcs[] = {
        {.name = "finish", .offset = 20, .size = 8, .file = 1, .line = 73},
        {.name = "walk", .linkage_name = "_walk", .size = 16, .line = 10, .return_type = 3,
         .variables = vars, .variable_count = 2, .lines = rows, .line_count = 4}
    };
    DebugUnit unit = {"/src", "debug fixture", files, 2, types, 3, funcs, 2};
    MeBuilder m;
    me_init(&m);
    /* Force a nonzero, aligned virtual address and a section ordinal other than one. */
    me_emit(&m, me_sec(&m, "__TEXT", "__const", 0, 0), "abc", 3);
    int text = me_sec(&m, "__TEXT", "__text", 4, S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS);
    me_def_here(&m, "_walk", text, true, false, false);
    for (int i = 0; i < 7; ++i)
        me_emit_u32(&m, text, (i == 3 || i == 6) ? 0xd65f03c0u : 0xd503201fu);
    me_def(&m, "_finish", text, 20, true, false, false);

    CHECK(rejected(&m, -1, &unit));
    CHECK(rejected(&m, m.nsecs, &unit));
    CHECK(rejected(&m, text, NULL));
#define INVALID(field, value) do { \
    uint64_t saved = (field); (field) = (value); \
    CHECK(rejected(&m, text, &unit)); (field) = saved; \
} while (0)
    INVALID(funcs[1].file, 2);
    INVALID(funcs[1].return_type, 4);
    INVALID(funcs[0].size, 0);
    INVALID(funcs[0].size, 9);
    INVALID(funcs[0].offset, UINT64_MAX - 3);
    INVALID(funcs[0].offset, 12);
    INVALID(rows[1].offset, 9);
    INVALID(rows[3].offset, 16);
    INVALID(rows[2].file, 2);
    INVALID(rows[2].flags, 4);
    INVALID(vars[0].value, -1);
    INVALID(unit.type_count, SIZE_MAX);
    INVALID(unit.function_count, SIZE_MAX);
    INVALID(vars[0].type, 0);
    INVALID(vars[1].line, 0);
    INVALID(vars[1].file, 2);
    INVALID(types[2].byte_size, 0);
    INVALID(types[1].target, 4);
    INVALID(fields[1].offset, 12);
    INVALID(fields[0].type, 4);
#undef INVALID
    int used = m.nsecs;
    m.nsecs = ME_MAX_SECS - 1;
    CHECK(rejected(&m, text, &unit));
    m.nsecs = used;
    bool emitted = debug_info_emit(&m, text, &unit);
    CHECK(emitted);
    if (emitted) {
        check_sections(&m, text);
        CHECK(rejected(&m, text, &unit));
        if (argc == 2) CHECK(me_write_obj(&m, argv[1], 13u << 16, 13u << 16));
    }
    me_free(&m);

    /* Exercise large ULEB and SLEB operands, zero-based text, and leaf types. */
    me_init(&m);
    text = me_sec(&m, "__TEXT", "__text", 2, S_ATTR_PURE_INSTRUCTIONS);
    me_emit(&m, text, NULL, 512);
    DebugLine wide[] = {{0, 0, 1, 0, 0}, {256, 1, 100000, 512, 0}, {508, 0, 0, 0, DEBUG_LINE_CONTINUES}};
    DebugFunction wide_fn = {.name = "wide", .size = 512, .line = 1, .lines = wide, .line_count = 3};
    DebugType more[] = {
        {.kind = DEBUG_STRUCT, .name = "Empty"},
        {.kind = DEBUG_POINTER, .name = "Raw"},
        {.kind = DEBUG_POINTER, .name = "Ref", .target = 1},
        {.kind = DEBUG_POINTER}
    };
    DebugUnit extra = {.files = files, .file_count = 2, .types = more, .type_count = 4,
                       .functions = &wide_fn, .function_count = 1};
    CHECK(debug_info_emit(&m, text, &extra));
    const MeSec *line = section(&m, "__debug_line");
    static const uint8_t advance[] = {2, 0x80, 2, 3, 0x9f, 0x8d, 6, 1};
    CHECK(contains(line, advance, sizeof(advance)));
    me_free(&m);
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
