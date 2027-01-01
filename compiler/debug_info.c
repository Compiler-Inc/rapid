#include "debug_info.h"

#include <limits.h>

enum Section { ABBREV, INFO, STRINGS, LINE, LINE_STRINGS, RANGES, RNGLISTS, ADDRESSES, SECTION_COUNT };

typedef struct DebugStringEntry {
    uint32_t hash, offset;
} DebugStringEntry;

/* DWARF32 contributions with 64-bit addresses. A zero section ordinal
 * indicates linked addresses, which need no object relocations. */
typedef struct Buffer {
    uint8_t *data;
    size_t len, cap;
    struct relocation_info *rels;
    size_t nrels, cap_rels;
    uint64_t base;
    unsigned ordinal;
    unsigned symbol_count;          /* of the object */
    DebugStringEntry *strings;
    size_t string_count, string_cap;
    bool failed;
} Buffer;

enum Abbrev {
    ABB_UNIT = 1, ABB_BASE, ABB_STRUCT, ABB_FIELD, ABB_POINTER, ABB_VOID_POINTER,
    ABB_NAMED_POINTER, ABB_NAMED_VOID_POINTER, ABB_PARAMETER, ABB_LOCAL, ABB_EMPTY_STRUCT,
    ABB_EMPTY_UNIT, ABB_FUNCTION    /* and behind it one for each set of FN_* that is used */
};

enum FunctionShape {
    FN_CHILDREN = 1, FN_RESULT = 2, FN_NAME = 4, FN_PLACE = 8, FN_ARTIFICIAL = 16, FN_EXTERNAL = 32, FN_SHAPES = 64
};

/* Relocation addresses are signed 32-bit section offsets. Linked DWARF32
 * contributions reserve the length values starting at 0xfffffff0. */
static size_t section_limit(const Buffer *b) {
    return b->ordinal ? INT32_MAX : UINT32_C(0xffffffef);
}

static void append(Buffer *b, const void *ptr, size_t n) {
    if (b->failed) return;
    if (n > section_limit(b) - b->len) {
        b->failed = true;
        return;
    }
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap < b->len + n) cap *= 2;
        uint8_t *data = realloc(b->data, cap);
        if (!data) {
            b->failed = true;
            return;
        }
        b->data = data;
        b->cap = cap;
    }
    memcpy(b->data + b->len, ptr, n);
    b->len += n;
}

static void u8(Buffer *b, uint8_t v) { append(b, &v, 1); }
static void u16(Buffer *b, uint16_t v) { append(b, &v, 2); }
static void u32(Buffer *b, uint32_t v) { append(b, &v, 4); }
static void u64(Buffer *b, uint64_t v) { append(b, &v, 8); }

static void patch32(Buffer *b, size_t at, uint32_t value) {
    if (!b->failed) memcpy(b->data + at, &value, sizeof(value));
}

static void uleb(Buffer *b, uint64_t v) {
    do {
        uint8_t byte = (uint8_t)(v & 127);
        v >>= 7;
        u8(b, v ? byte | 128 : byte);
    } while (v);
}

static void sleb(Buffer *b, int64_t v) {
    for (;;) {
        uint8_t byte = (uint8_t)((uint64_t)v & 127);
        v >>= 7;
        if ((v == 0 && !(byte & 64)) || (v == -1 && (byte & 64))) {
            u8(b, byte);
            return;
        }
        u8(b, byte | 128);
    }
}

/* Offsets remain valid as either string section grows. Bucket order
 * does not affect the emitted bytes. */
static bool grow_strings(Buffer *b) {
    size_t cap = b->string_cap ? b->string_cap * 2 : 256;
    DebugStringEntry *entries = calloc(cap, sizeof(*entries));
    if (!entries) return false;
    for (size_t i = 0; i < b->string_cap; i++) {
        DebugStringEntry e = b->strings[i];
        if (!e.hash) continue;
        size_t j = e.hash & (cap - 1);
        while (entries[j].hash) j = (j + 1) & (cap - 1);
        entries[j] = e;
    }
    free(b->strings);
    b->strings = entries;
    b->string_cap = cap;
    return true;
}

static uint32_t put_string(Buffer *b, const char *s) {
    if (b->failed) return 0;
    uint32_t offset = (uint32_t)b->len;
    if (!b->string_cap) {
        append(b, s, strlen(s) + 1);
        return offset;
    }
    uint32_t hash = UINT32_C(2166136261);
    size_t len = 0;
    while (s[len]) hash = (hash ^ (uint8_t)s[len++]) * UINT32_C(16777619);
    if (!hash) hash = 1;
    if (b->string_count >= b->string_cap * 3 / 4 && !grow_strings(b)) {
        b->failed = true;
        return 0;
    }
    size_t i = hash & (b->string_cap - 1);
    while (b->strings[i].hash) {
        DebugStringEntry e = b->strings[i];
        if (e.hash == hash && !strcmp((const char *)b->data + e.offset, s)) return e.offset;
        i = (i + 1) & (b->string_cap - 1);
    }
    append(b, s, len + 1);
    if (b->failed) return 0;
    b->strings[i] = (DebugStringEntry){hash, offset};
    b->string_count++;
    return offset;
}

/* Local unsigned relocations use a one-based section ordinal and the
 * original object address as addend. No synthetic symbols are needed. */
static void address_of(Buffer *b, unsigned ordinal, bool is_symbol, uint64_t value) {
    if (b->failed) return;
    if (!ordinal && !is_symbol) {
        u64(b, value);
        return;
    }
    if (b->nrels == b->cap_rels) {
        size_t cap = b->cap_rels ? b->cap_rels * 2 : 16;
        struct relocation_info *rels = realloc(b->rels, cap * sizeof(*rels));
        if (!rels) {
            b->failed = true;
            return;
        }
        b->rels = rels;
        b->cap_rels = cap;
    }
    b->rels[b->nrels++] = (struct relocation_info){
        .r_address = (int32_t)b->len, .r_symbolnum = ordinal, .r_extern = is_symbol,
        .r_length = 3, .r_type = ARM64_RELOC_UNSIGNED
    };
    u64(b, value);
}
static void address(Buffer *b, uint64_t offset) { address_of(b, b->ordinal, false, b->base + offset); }

/* LINE PROGRAM */

enum {
    LINE_BASE = -5, LINE_RANGE = 14, LINE_OPCODE_BASE = 13,
    LNS_COPY = 1, LNS_ADVANCE_PC = 2, LNS_ADVANCE_LINE = 3,
    LNS_SET_FILE = 4, LNS_SET_COLUMN = 5, LNS_NEGATE_STMT = 6, LNS_SET_PROLOGUE_END = 10,
    LNE_END_SEQUENCE = 1, LNE_SET_ADDRESS = 2,
    LNCT_PATH = 1, LNCT_DIRECTORY_INDEX = 2,
    LINE_FORM_UDATA = 0x0f, LINE_FORM_STRP = 0x1f
};

/* A special opcode advances both registers and commits the row. Bound the
 * address delta before multiplying, including for very large gaps. */
static void emit_line_delta(Buffer *b, uint64_t pc, int64_t line) {
    if ((pc || line) && line >= LINE_BASE && line < LINE_BASE + LINE_RANGE &&
        pc <= (UINT8_MAX - LINE_OPCODE_BASE) / LINE_RANGE) {
        uint64_t opcode = LINE_OPCODE_BASE + pc * LINE_RANGE + (uint64_t)(line - LINE_BASE);
        if (opcode <= UINT8_MAX) {
            u8(b, (uint8_t)opcode);
            return;
        }
    }
    if (pc) {
        u8(b, LNS_ADVANCE_PC);
        uleb(b, pc);
    }
    if (line) {
        u8(b, LNS_ADVANCE_LINE);
        sleb(b, line);
    }
    u8(b, LNS_COPY);
}

static void emit_line_sequence(Buffer *b, const DebugFunction *fn) {
    u8(b, 0);
    uleb(b, 9);
    u8(b, LNE_SET_ADDRESS);
    address(b, fn->offset);

    /* Set the first file explicitly. The file table is zero-based in v5. */
    DebugLine prev = { .offset = fn->offset, .line = 1 };
    DebugLine decl = { .offset = fn->offset, .file = fn->file, .line = fn->line };
    const DebugLine *rows = fn->line_count ? fn->lines : &decl;
    size_t count = fn->line_count ? fn->line_count : 1;
    bool continues = false;
    for (size_t i = 0; i < count && !b->failed; i++) {
        const DebugLine *row = &rows[i];
        if (i == 0 || row->file != prev.file) {
            u8(b, LNS_SET_FILE);
            uleb(b, row->file);
        }
        if (row->column != prev.column) {
            u8(b, LNS_SET_COLUMN);
            uleb(b, row->column);
        }
        if (continues != ((row->flags & DEBUG_LINE_CONTINUES) != 0)) {
            u8(b, LNS_NEGATE_STMT);
            continues = !continues;
        }
        if (row->flags & DEBUG_LINE_BODY) u8(b, LNS_SET_PROLOGUE_END);
        emit_line_delta(b, row->offset - prev.offset, (int64_t)row->line - prev.line);
        prev = *row;
    }

    /* The end row belongs at the exclusive limit, even across padding. */
    u8(b, LNS_ADVANCE_PC);
    uleb(b, fn->offset + fn->size - prev.offset);
    u8(b, 0);
    uleb(b, 1);
    u8(b, LNE_END_SEQUENCE);
}

static void emit_lines(Buffer *b, Buffer *strings, const DebugUnit *unit,
                       const DebugFunction *const *ordered) {
    static const uint8_t operands[LINE_OPCODE_BASE - 1] = {
        0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1
    };
    size_t start = b->len;
    u32(b, 0);
    u16(b, 5);
    u8(b, 8);                  /* address size */
    u8(b, 0);                  /* segment selector size */
    size_t header = b->len;
    u32(b, 0);
    u8(b, 1);                  /* address increments are bytes */
    u8(b, 1);                  /* one operation per instruction */
    u8(b, 1);                  /* default is_stmt */
    u8(b, (uint8_t)LINE_BASE);
    u8(b, LINE_RANGE);
    u8(b, LINE_OPCODE_BASE);
    for (size_t i = 0; i < sizeof(operands); i++) u8(b, operands[i]);

    const char *dir = unit->directory;
    u8(b, 1);
    uleb(b, LNCT_PATH);
    uleb(b, LINE_FORM_STRP);
    uleb(b, 1);
    u32(b, put_string(strings, dir && *dir ? dir : "."));

    u8(b, 2);
    uleb(b, LNCT_PATH);
    uleb(b, LINE_FORM_STRP);
    uleb(b, LNCT_DIRECTORY_INDEX);
    uleb(b, LINE_FORM_UDATA);
    uleb(b, unit->file_count);
    for (size_t i = 0; i < unit->file_count && !b->failed && !strings->failed; i++) {
        u32(b, put_string(strings, unit->files[i]));
        uleb(b, 0);            /* compilation directory */
    }
    if (b->failed || strings->failed || b->len - header - 4 > UINT32_MAX) {
        b->failed = true;
        return;
    }
    patch32(b, header, (uint32_t)(b->len - header - 4));

    for (size_t i = 0; i < unit->function_count && !b->failed; i++)
        emit_line_sequence(b, ordered[i]);
    if (b->failed || b->len - start - 4 >= 0xfffffff0u) {
        b->failed = true;
        return;
    }
    patch32(b, start, (uint32_t)(b->len - start - 4));
}

/* TYPE ENTRIES */

/* DW_FORM_ref4 stores a unit-relative offset. For a forward reference,
 * temporarily link the four-byte slots by their section positions. Only
 * resolved entries in offsets[] contain unit-relative type offsets. */
static void emit_type_ref(Buffer *info, uint32_t *offsets, size_t current, uint32_t target) {
    uint32_t value = offsets[target];
    if (target > current) offsets[target] = (uint32_t)info->len;
    u32(info, value);
}

static void emit_types(Buffer *info, Buffer *strings, const DebugUnit *unit, uint32_t *offsets,
                       size_t start) {
    for (size_t i = 0; i < unit->type_count && !info->failed && !strings->failed; i++) {
        const DebugType *type = &unit->types[i];
        size_t id = i + 1;
        uint32_t slot = offsets[id];
        offsets[id] = (uint32_t)(info->len - start);
        while (slot) {
            uint32_t next;
            memcpy(&next, info->data + slot, sizeof(next));
            patch32(info, slot, offsets[id]);
            slot = next;
        }
        switch (type->kind) {
            case DEBUG_BASE:
                uleb(info, ABB_BASE);
                u32(info, put_string(strings, type->name));
                u8(info, (uint8_t)type->encoding);
                uleb(info, type->byte_size);
                break;
            case DEBUG_STRUCT:
                uleb(info, type->field_count ? ABB_STRUCT : ABB_EMPTY_STRUCT);
                u32(info, put_string(strings, type->name));
                uleb(info, type->byte_size);
                for (size_t j = 0; j < type->field_count && !info->failed && !strings->failed; j++) {
                    const DebugField *field = &type->fields[j];
                    uleb(info, ABB_FIELD);
                    u32(info, put_string(strings, field->name));
                    emit_type_ref(info, offsets, id, field->type);
                    uleb(info, field->offset);
                }
                if (type->field_count) u8(info, 0);
                break;
            case DEBUG_POINTER: {
                bool named = type->name && type->name[0];
                if (named) {
                    uleb(info, type->target ? ABB_NAMED_POINTER : ABB_NAMED_VOID_POINTER);
                    u32(info, put_string(strings, type->name));
                } else {
                    uleb(info, type->target ? ABB_POINTER : ABB_VOID_POINTER);
                }
                u8(info, 8);
                if (type->target)
                    emit_type_ref(info, offsets, id, type->target);
                break;
            }
        }
    }
}

/* Attributes and forms in the order written by the entry emitters. */
enum {
    AT_location = 0x02, AT_name = 0x03, AT_byte_size = 0x0b, AT_stmt_list = 0x10,
    AT_low_pc = 0x11, AT_high_pc = 0x12, AT_language = 0x13, AT_comp_dir = 0x1b,
    AT_producer = 0x25, AT_data_member_location = 0x38, AT_decl_file = 0x3a,
    AT_decl_line = 0x3b, AT_artificial = 0x34, AT_external = 0x3f, AT_encoding = 0x3e, AT_frame_base = 0x40, AT_type = 0x49,
    AT_ranges = 0x55, AT_linkage_name = 0x6e, AT_addr_base = 0x73
};
enum {
    FORM_addr = 1, FORM_data2 = 5, FORM_data8 = 7, FORM_data1 = 0x0b, FORM_strp = 0x0e,
    FORM_udata = 0x0f, FORM_ref4 = 0x13, FORM_sec_offset = 0x17, FORM_exprloc = 0x18,
    FORM_flag_present = 0x19
};

static unsigned function_shape(const DebugFunction *f) {
    return (f->variable_count ? FN_CHILDREN : 0u) | (f->return_type ? FN_RESULT : 0u) | (f->name && *f->name ? FN_NAME : 0u) |
           (f->line ? FN_PLACE : 0u) | (f->artificial ? FN_ARTIFICIAL : 0u) | (f->external ? FN_EXTERNAL : 0u);
}

/* emit_info writes their values. */
enum { UNIT_BYTES = 26 };
static void unit_attributes(Buffer *b) {
    const uint8_t table[] = {
        AT_producer, FORM_strp, AT_language, FORM_data2, AT_name, FORM_strp,
        AT_comp_dir, FORM_strp, AT_stmt_list, FORM_sec_offset,
        AT_addr_base, FORM_sec_offset, AT_ranges, FORM_sec_offset
    };
    append(b, table, sizeof(table));
}

static void emit_unit_abbrev(Buffer *b, uint8_t code, bool has_entries) {
    u8(b, code);
    u8(b, 0x11);
    u8(b, has_entries);
    unit_attributes(b);
    u16(b, 0);
}

static void emit_function_abbrev(Buffer *b, unsigned shape) {
    static const uint8_t start[] = {AT_linkage_name, FORM_strp, AT_low_pc, FORM_addr, AT_high_pc, FORM_data8,
                                    AT_frame_base, FORM_exprloc};
    static const struct { uint8_t shape, attribute, form; } more[] = {
        {FN_NAME, AT_name, FORM_strp}, {FN_PLACE, AT_decl_file, FORM_udata}, {FN_PLACE, AT_decl_line, FORM_udata},
        {FN_ARTIFICIAL, AT_artificial, FORM_flag_present}, {FN_EXTERNAL, AT_external, FORM_flag_present},
        {FN_RESULT, AT_type, FORM_ref4}
    };
    uleb(b, ABB_FUNCTION + shape);
    u8(b, 0x2e); /* DW_TAG_subprogram */
    u8(b, (shape & FN_CHILDREN) != 0);
    append(b, start, sizeof(start));
    for (size_t i = 0; i < sizeof(more) / sizeof(*more); i++) {
        if (!(shape & more[i].shape)) continue;
        u8(b, more[i].attribute);
        u8(b, more[i].form);
    }
    u16(b, 0);
}

static void emit_abbrevs(Buffer *b, bool has_entries, bool has_empty, const bool *shapes) {
    /* All tags, attribute codes and forms used here fit in one ULEB byte. */
    emit_unit_abbrev(b, ABB_UNIT, has_entries);
    if (has_entries && has_empty) emit_unit_abbrev(b, ABB_EMPTY_UNIT, false);
    static const uint8_t table[] = {
        ABB_BASE, 0x24, 0,
            AT_name, FORM_strp, AT_encoding, FORM_data1, AT_byte_size, FORM_udata, 0, 0,
        ABB_STRUCT, 0x13, 1,
            AT_name, FORM_strp, AT_byte_size, FORM_udata, 0, 0,
        ABB_EMPTY_STRUCT, 0x13, 0, AT_name, FORM_strp, AT_byte_size, FORM_udata, 0, 0,
        ABB_FIELD, 0x0d, 0,
            AT_name, FORM_strp, AT_type, FORM_ref4, AT_data_member_location, FORM_udata, 0, 0,
        ABB_POINTER, 0x0f, 0, AT_byte_size, FORM_data1, AT_type, FORM_ref4, 0, 0,
        ABB_VOID_POINTER, 0x0f, 0, AT_byte_size, FORM_data1, 0, 0,
        ABB_NAMED_POINTER, 0x0f, 0,
            AT_name, FORM_strp, AT_byte_size, FORM_data1, AT_type, FORM_ref4, 0, 0,
        ABB_NAMED_VOID_POINTER, 0x0f, 0, AT_name, FORM_strp, AT_byte_size, FORM_data1, 0, 0,
        ABB_PARAMETER, 0x05, 0,
            AT_name, FORM_strp, AT_type, FORM_ref4, AT_decl_file, FORM_udata,
            AT_decl_line, FORM_udata, AT_location, FORM_exprloc, 0, 0,
        ABB_LOCAL, 0x34, 0,
            AT_name, FORM_strp, AT_type, FORM_ref4, AT_decl_file, FORM_udata,
            AT_decl_line, FORM_udata, AT_location, FORM_exprloc, 0, 0,
    };
    append(b, table, sizeof(table));
    for (unsigned shape = 0; shape < FN_SHAPES; shape++)
        if (shapes[shape]) emit_function_abbrev(b, shape);
}

static void emit_variable(Buffer *info, Buffer *strings, const DebugVariable *v,
                          const uint32_t *offsets) {
    uleb(info, v->parameter ? ABB_PARAMETER : ABB_LOCAL);
    u32(info, put_string(strings, v->name));
    u32(info, offsets[v->type]);
    uleb(info, v->file);
    uleb(info, v->line);
    /* A single location operation plus an int32 operand takes at most six
     * bytes, so the expression length always fits in a single ULEB byte. */
    size_t at = info->len;
    u8(info, 0);
    if (v->location == DEBUG_FRAME_OFFSET) {
        u8(info, 0x91); /* DW_OP_fbreg */
        sleb(info, v->value);
    } else if (v->location == DEBUG_REGISTER) {
        if (v->value < 32) u8(info, (uint8_t)(0x50 + v->value));
        else {
            u8(info, 0x90); /* DW_OP_regx */
            uleb(info, (uint32_t)v->value);
        }
    }
    if (!info->failed) info->data[at] = (uint8_t)(info->len - at - 1);
}

/* A TREE OF ENTRIES */

static const struct { uint8_t code, size; } forms[] = {    /* size 0: it depends on the value */
    [DEBUG_FORM_STRING] = {FORM_strp, 4}, [DEBUG_FORM_NUMBER] = {FORM_udata, 0}, [DEBUG_FORM_FLAG] = {FORM_flag_present, 0},
    [DEBUG_FORM_ENTRY] = {FORM_ref4, 4}, [DEBUG_FORM_ADDRESS] = {FORM_addr, 8}, [DEBUG_FORM_RANGES] = {FORM_sec_offset, 4},
    [DEBUG_FORM_EXPRESSION] = {FORM_exprloc, 0}, [DEBUG_FORM_STORAGE] = {FORM_exprloc, 0}
};
enum { FORM_COUNT = sizeof(forms) / sizeof(*forms) };

/* The next one in the order of the section. *closed: how many lists of children end before it. */
static DebugEntry *next_entry(const DebugEntry *e, const DebugEntry *root, unsigned *closed) {
    *closed = 0;
    if (e->first) return e->first;
    for (; e != root; e = e->parent) {
        if (e->next) return e->next;
        ++*closed;
    }
    return NULL;
}

typedef struct Shapes {             /* entries with equal tags, attributes and forms share an abbreviation */
    const DebugEntry **slots;
    size_t count, cap;
} Shapes;

static uint32_t shape_hash(const DebugEntry *e) {
    uint32_t h = (UINT32_C(2166136261) ^ (e->tag * 2u + (e->first != NULL) + (e->parent ? 0 : 65536u * 2))) * 16777619u;
    for (uint32_t i = 0; i < e->attribute_count; i++)
        h = (h ^ (e->attributes[i].name * 16u + forms[e->attributes[i].form].code * 65536u)) * 16777619u;
    return h ^ h >> 15;
}

static bool same_shape(const DebugEntry *a, const DebugEntry *b) {
    if (a->tag != b->tag || !a->first != !b->first || !a->parent != !b->parent || a->attribute_count != b->attribute_count) return false;
    for (uint32_t i = 0; i < a->attribute_count; i++)
        if (a->attributes[i].name != b->attributes[i].name ||
            forms[a->attributes[i].form].code != forms[b->attributes[i].form].code) return false;
    return true;
}

static bool grow_shapes(Shapes *s) {
    size_t cap = s->cap ? s->cap * 2 : 64;
    const DebugEntry **slots = calloc(cap, sizeof(*slots));
    if (!slots) return false;
    for (size_t i = 0; i < s->cap; i++) {
        if (!s->slots[i]) continue;
        size_t j = shape_hash(s->slots[i]) & (cap - 1);
        while (slots[j]) j = (j + 1) & (cap - 1);
        slots[j] = s->slots[i];
    }
    free(s->slots);
    s->slots = slots;
    s->cap = cap;
    return true;
}

/* Numbers follow the fixed ones. */
static bool assign_shape(Buffer *abbrev, Shapes *s, DebugEntry *e) {
    if (2 * (s->count + 1) > s->cap && !grow_shapes(s)) return false;
    size_t i = shape_hash(e) & (s->cap - 1);
    while (s->slots[i] && !same_shape(s->slots[i], e)) i = (i + 1) & (s->cap - 1);
    if (s->slots[i]) {
        e->abbreviation = s->slots[i]->abbreviation;
        return true;
    }
    s->slots[i] = e;
    e->abbreviation = (uint32_t)(ABB_FUNCTION + FN_SHAPES + s->count++);
    uleb(abbrev, e->abbreviation);
    uleb(abbrev, e->tag);
    u8(abbrev, e->first != NULL);
    if (!e->parent) unit_attributes(abbrev);
    for (uint32_t n = 0; n < e->attribute_count; n++) {
        uleb(abbrev, e->attributes[n].name);
        uleb(abbrev, forms[e->attributes[n].form].code);
    }
    u16(abbrev, 0);
    return true;
}

static size_t uleb_size(uint64_t v) {
    size_t n = 1;
    while (v >>= 7) n++;
    return n;
}

static bool valid_attribute(const Buffer *info, const DebugAttribute *a, uint64_t text_size) {
    if (!a->name || a->form >= FORM_COUNT) return false;
    switch ((DebugForm)a->form) {
    case DEBUG_FORM_STRING: return a->as.string != NULL;
    case DEBUG_FORM_NUMBER: case DEBUG_FORM_FLAG: return true;
    case DEBUG_FORM_ENTRY: return a->as.entry != NULL;
    case DEBUG_FORM_ADDRESS: return a->as.number < text_size;
    case DEBUG_FORM_EXPRESSION: return a->length && a->as.bytes;
    case DEBUG_FORM_STORAGE: return !info->ordinal || a->length < info->symbol_count;
    case DEBUG_FORM_RANGES:
        if (!a->length || !a->as.ranges) return false;
        for (uint32_t i = 0; i < a->length; i++)
            if (a->as.ranges[i].start >= a->as.ranges[i].end || a->as.ranges[i].end > text_size ||
                (i && a->as.ranges[i].start < a->as.ranges[i - 1].end)) return false;
        return true;
    }
    return false;
}

static size_t attribute_size(const DebugAttribute *a) {
    switch ((DebugForm)a->form) {
    case DEBUG_FORM_NUMBER: return uleb_size(a->as.number);
    case DEBUG_FORM_EXPRESSION: return uleb_size(a->length) + a->length;
    case DEBUG_FORM_STORAGE: return 1 + 9;
    default: return forms[a->form].size;
    }
}

/* All places are known before the first byte is written, so references go straight in, forward ones too. `at`: behind
 * the attributes that every unit has. */
static bool lay_out(Buffer *b, Shapes *shapes, DebugEntry *root, size_t fixed, uint64_t text_size) {
    size_t at = 12;
    unsigned closed;
    for (DebugEntry *e = root; e; e = next_entry(e, root, &closed), at += e ? closed : 0) {
        if (!e->tag || (e->attribute_count && !e->attributes)) return false;
        for (uint32_t i = 0; i < e->attribute_count; i++)
            if (!valid_attribute(&b[INFO], &e->attributes[i], text_size)) return false;
        if (!assign_shape(&b[ABBREV], shapes, e)) return false;
        if (at > section_limit(&b[INFO])) return false;
        e->offset = (uint32_t)at;
        at += uleb_size(e->abbreviation) + (e == root ? fixed : 0);
        for (uint32_t i = 0; i < e->attribute_count; i++) at += attribute_size(&e->attributes[i]);
    }
    return true;
}

static void emit_attribute(Buffer *b, const DebugAttribute *a) {
    Buffer *info = &b[INFO], *lists = &b[RNGLISTS];
    switch ((DebugForm)a->form) {
    case DEBUG_FORM_STRING: u32(info, put_string(&b[STRINGS], a->as.string)); return;
    case DEBUG_FORM_NUMBER: uleb(info, a->as.number); return;
    case DEBUG_FORM_FLAG: return;
    case DEBUG_FORM_ENTRY:
        if (!a->as.entry->offset) info->failed = true;      /* it stands in no unit */
        u32(info, a->as.entry->offset);
        return;
    case DEBUG_FORM_ADDRESS: address(info, a->as.number); return;
    case DEBUG_FORM_EXPRESSION:
        uleb(info, a->length);
        append(info, a->as.bytes, a->length);
        return;
    case DEBUG_FORM_STORAGE:
        u8(info, 9);
        u8(info, 0x03); /* DW_OP_addr */
        if (info->ordinal) address_of(info, a->length, true, 0);
        else u64(info, a->as.number);
        return;
    case DEBUG_FORM_RANGES:
        u32(info, (uint32_t)lists->len);
        for (uint32_t i = 0; i < a->length; i++) {
            u8(lists, 7); /* DW_RLE_start_length */
            address(lists, a->as.ranges[i].start);
            uleb(lists, a->as.ranges[i].end - a->as.ranges[i].start);
        }
        u8(lists, 0);
        return;
    }
}

static void emit_tree(Buffer *b, const DebugEntry *root, size_t start) {
    unsigned closed;
    for (const DebugEntry *e = root; e && !b[INFO].failed && !b[STRINGS].failed && !b[RNGLISTS].failed; ) {
        if (e != root) {
            if (b[INFO].len - start != e->offset) b[INFO].failed = true;
            uleb(&b[INFO], e->abbreviation);
        }
        for (uint32_t i = 0; i < e->attribute_count; i++) emit_attribute(b, &e->attributes[i]);
        e = next_entry(e, root, &closed);
        while (closed--) u8(&b[INFO], 0);
    }
}

static void emit_info(Buffer *b, const DebugUnit *unit, const DebugFunction *const *ordered,
                      uint32_t *offsets, uint32_t unit_code, size_t address_start, size_t list_start) {
    Buffer *info = &b[INFO], *strings = &b[STRINGS];
    size_t start = info->len;
    u32(info, 0);
    u16(info, 5);
    u8(info, 1); /* DW_UT_compile */
    u8(info, 8);
    u32(info, 0); /* abbreviation offset */
    uleb(info, unit_code);
    u32(info, put_string(strings, unit->producer ? unit->producer : "rapidc"));
    u16(info, 0x1e); /* DW_LANG_Swift */
    u32(info, put_string(strings, unit->files[0]));
    u32(info, put_string(strings, unit->directory && *unit->directory ? unit->directory : "."));
    /* The lines are appended after this. Addresses and ranges are there; the tree adds more ranges. */
    u32(info, (uint32_t)b[LINE].len);
    u32(info, (uint32_t)address_start + 8);
    u32(info, (uint32_t)list_start + 12);
    if (unit->root) {
        emit_tree(b, unit->root, start);
        patch32(info, start, (uint32_t)(info->len - start - 4));
        return;
    }
    emit_types(info, strings, unit, offsets, start);
    for (size_t i = 0; i < unit->function_count && !info->failed && !strings->failed; i++) {
        const DebugFunction *f = ordered[i];
        unsigned shape = function_shape(f);
        uleb(info, ABB_FUNCTION + shape);
        u32(info, put_string(strings, f->linkage_name && *f->linkage_name ? f->linkage_name : f->name));
        address(info, f->offset);
        u64(info, f->size); /* constant high_pc is relative to low_pc */
        uleb(info, 1);
        u8(info, 0x6d); /* DW_OP_reg29 */
        if (shape & FN_NAME) u32(info, put_string(strings, f->name));
        if (shape & FN_PLACE) {
            uleb(info, f->file);
            uleb(info, f->line);
        }
        if (f->return_type) u32(info, offsets[f->return_type]);
        for (size_t j = 0; j < f->variable_count; j++)
            emit_variable(info, strings, &f->variables[j], offsets);
        if (f->variable_count) u8(info, 0);
    }
    if (unit->function_count || unit->type_count) u8(info, 0);
    patch32(info, start, (uint32_t)(info->len - start - 4));
}

/* The length of the list section is set when the unit is finished.
 * DW_AT_ranges in a v5 unit addresses .debug_rnglists. Retain a parallel
 * .debug_ranges list for consumers of the earlier address-pair format. */
static void emit_ranges(Buffer *lists, Buffer *ranges, Buffer *addresses,
                        const DebugFunction *const *ordered, size_t count) {
    /* An explicit DW_AT_addr_base lets the debug linker rebase indexed
     * ranges when the object becomes part of a linked image. */
    size_t addr_start = addresses->len;
    u32(addresses, 0);
    u16(addresses, 5);
    u8(addresses, 8);
    u8(addresses, 0);
    u32(lists, 0);
    u16(lists, 5);
    u8(lists, 8);
    u8(lists, 0);
    u32(lists, 0);
    for (size_t i = 0; i < count; i++) {
        const DebugFunction *f = ordered[i];
        address(addresses, f->offset);
        u8(lists, 3); /* DW_RLE_startx_length */
        uleb(lists, i);
        uleb(lists, f->size);
        address(ranges, f->offset);
        address(ranges, f->offset + f->size);
    }
    u8(lists, 0);
    patch32(addresses, addr_start, (uint32_t)(addresses->len - addr_start - 4));
    u64(ranges, 0);
    u64(ranges, 0);
}

static bool valid_name(const char *s) {
    return s && *s;
}

static bool valid_types(const DebugUnit *u) {
    for (size_t i = 0; i < u->type_count; i++) {
        const DebugType *t = &u->types[i];
        if (t->kind == DEBUG_POINTER) {
            if (t->target > u->type_count || (t->byte_size && t->byte_size != 8)) return false;
            continue;
        }
        if (!valid_name(t->name)) return false;
        if (t->kind == DEBUG_BASE) {
            if (!t->byte_size || !((t->encoding >= DEBUG_ADDRESS && t->encoding <= DEBUG_BOOLEAN) ||
                (t->encoding >= DEBUG_FLOAT && t->encoding <= DEBUG_UNSIGNED_CHAR) ||
                t->encoding == DEBUG_UTF)) return false;
            continue;
        }
        if (t->kind != DEBUG_STRUCT || t->field_count > UINT32_MAX ||
            (t->field_count && !t->fields)) return false;
        for (size_t j = 0; j < t->field_count; j++) {
            const DebugField *field = &t->fields[j];
            if (!valid_name(field->name) || !field->type || field->type > u->type_count ||
                field->offset > t->byte_size) return false;
            const DebugType *member = &u->types[field->type - 1];
            uint32_t width = member->kind == DEBUG_POINTER ? 8 : member->byte_size;
            if (width > t->byte_size - field->offset) return false;
        }
    }
    return true;
}

static bool valid_function(const DebugUnit *u, const DebugFunction *f, uint64_t text_size) {
    if ((!valid_name(f->name) && !valid_name(f->linkage_name)) || f->file >= u->file_count ||
        !f->size || f->offset > text_size || f->size > text_size - f->offset ||
        f->return_type > u->type_count || f->line_count > UINT32_MAX ||
        f->variable_count > UINT32_MAX || (f->line_count && !f->lines) ||
        (f->variable_count && !f->variables)) return false;
    uint64_t pc = f->offset;
    for (size_t i = 0; i < f->line_count; i++) {
        const DebugLine *row = &f->lines[i];
        if (row->offset < pc || row->offset >= f->offset + f->size ||
            row->file >= u->file_count || row->flags > (DEBUG_LINE_CONTINUES | DEBUG_LINE_BODY)) return false;
        pc = row->offset;
    }
    for (size_t i = 0; i < f->variable_count; i++) {
        const DebugVariable *v = &f->variables[i];
        if (!valid_name(v->name) || !v->type || v->type > u->type_count ||
            v->file >= u->file_count || !v->line || (unsigned)v->location > DEBUG_FRAME_OFFSET ||
            (v->location == DEBUG_REGISTER && v->value < 0)) return false;
    }
    return true;
}

static int by_address(const void *a, const void *b) {
    uint64_t x = (*(const DebugFunction *const *)a)->offset;
    uint64_t y = (*(const DebugFunction *const *)b)->offset;
    return (x > y) - (x < y);
}

static const char *const names[SECTION_COUNT] = {
    "__debug_abbrev", "__debug_info", "__debug_str", "__debug_line",
    "__debug_line_str", "__debug_ranges", "__debug_rnglists", "__debug_addr"
};

static bool valid_unit(const DebugUnit *unit) {
    if (unit->root && (unit->type_count || unit->root->tag != 0x11 || unit->root->parent || unit->root->next)) return false;
    if (!unit->files || !unit->file_count || unit->file_count > UINT32_MAX ||
        unit->type_count > UINT32_MAX || (unit->type_count && !unit->types) ||
        unit->function_count > UINT32_MAX || (unit->function_count && !unit->functions))
        return false;
    for (size_t i = 0; i < unit->file_count; i++)
        if (!valid_name(unit->files[i])) return false;
    return valid_types(unit);
}

/* Reuse sorting and type-fixup storage across units. Contributions append
 * directly to the final buffers, including section-relative string offsets. */
static bool encode_units(Buffer *b, const DebugUnit *units, size_t count, uint64_t text_size) {
    /* Each legacy range list needs one address pair per function and a terminator. */
    size_t pairs = section_limit(&b[RANGES]) / (2 * sizeof(uint64_t));
    if (!units || !count || count > pairs) return false;
    pairs -= count;
    size_t max_functions = 0, max_types = 0;
    bool has_empty = false, functions[FN_SHAPES] = {false};
    for (size_t i = 0; i < count; i++) {
        const DebugUnit *u = &units[i];
        if (u->function_count > pairs || !valid_unit(u)) return false;
        pairs -= u->function_count;
        if (!u->function_count && !u->type_count) has_empty = true;
        if (u->function_count > max_functions) max_functions = u->function_count;
        if (u->type_count > max_types) max_types = u->type_count;
        for (size_t j = 0; j < u->function_count && !u->root; j++) functions[function_shape(&u->functions[j])] = true;
    }
    Shapes shapes = {0};
    bool ok = false, has_entries = max_functions || max_types;
    const DebugFunction **ordered = max_functions ? malloc(max_functions * sizeof(*ordered)) : NULL;
    uint32_t *offsets = max_types ? malloc((max_types + 1) * sizeof(*offsets)) : NULL;
    if ((max_functions && !ordered) || (max_types && !offsets)) goto done;
    if (count > 1 && (!grow_strings(&b[STRINGS]) || !grow_strings(&b[LINE_STRINGS]))) goto done;
    emit_abbrevs(&b[ABBREV], has_entries, has_empty, functions);
    for (size_t i = 0; i < count; i++) {
        const DebugUnit *u = &units[i];
        bool sorted = true;
        for (size_t j = 0; j < u->function_count; j++) {
            ordered[j] = &u->functions[j];
            if (!valid_function(u, ordered[j], text_size)) goto done;
            if (j && ordered[j]->offset < ordered[j - 1]->offset) sorted = false;
        }
        if (!sorted) qsort(ordered, u->function_count, sizeof(*ordered), by_address);
        for (size_t j = 1; j < u->function_count; j++)
            if (ordered[j]->offset < ordered[j - 1]->offset + ordered[j - 1]->size) goto done;
        if (u->type_count) memset(offsets, 0, (u->type_count + 1) * sizeof(*offsets));
        uint32_t code = has_entries && !u->function_count && !u->type_count ? ABB_EMPTY_UNIT : ABB_UNIT;
        if (u->root) {
            if (!lay_out(b, &shapes, u->root, UNIT_BYTES, text_size)) goto done;
            code = u->root->abbreviation;
        }
        size_t addresses = b[ADDRESSES].len, lists = b[RNGLISTS].len;
        emit_ranges(&b[RNGLISTS], &b[RANGES], &b[ADDRESSES], ordered, u->function_count);
        emit_info(b, u, ordered, offsets, code, addresses, lists);
        patch32(&b[RNGLISTS], lists, (uint32_t)(b[RNGLISTS].len - lists - 4));
        emit_lines(&b[LINE], &b[LINE_STRINGS], u, ordered);
        for (int j = 0; j < SECTION_COUNT; j++)
            if (b[j].failed) goto done;
    }
    u8(&b[ABBREV], 0);
    ok = !b[ABBREV].failed;
done:
    free(shapes.slots);
    free(b[STRINGS].strings);
    free(b[LINE_STRINGS].strings);
    free(offsets);
    free(ordered);
    if (!ok) {
        for (int i = 0; i < SECTION_COUNT; i++) {
            free(b[i].data);
            free(b[i].rels);
        }
    }
    return ok;
}

bool debug_info_link(const DebugUnit *units, size_t count, DebugSections *out) {
    if (!out) return false;
    *out = (DebugSections){0};
    Buffer b[SECTION_COUNT] = {0};
    if (!encode_units(b, units, count, UINT64_MAX)) return false;
    for (int i = 0; i < SECTION_COUNT; i++)
        out->sections[i] = (DebugSection){names[i], b[i].data, b[i].len};
    out->count = SECTION_COUNT;
    return true;
}

void debug_info_free(DebugSections *sections) {
    if (!sections) return;
    for (size_t i = 0; i < sections->count; i++) free(sections->sections[i].data);
    *sections = (DebugSections){0};
}

static void attach(MeBuilder *m, Buffer *b, const char *name) {
    /* Mach-O section relocations are traditionally listed in descending order. */
    for (size_t i = 0; i < b->nrels / 2; i++) {
        size_t j = b->nrels - 1 - i;
        struct relocation_info tmp = b->rels[i];
        b->rels[i] = b->rels[j];
        b->rels[j] = tmp;
    }
    int index = me_sec(m, "__DWARF", name, 0, S_ATTR_DEBUG);
    MeSec *s = &m->secs[index];
    s->data = b->data;
    s->len = b->len;
    s->cap = b->cap;
    s->rels = b->rels;
    s->nrels = b->nrels;
    s->cap_rels = b->cap_rels;
}

bool debug_info_emit(MeBuilder *m, int text_section, const DebugUnit *unit) {
    if (!m || !unit || text_section < 0 || text_section >= m->nsecs ||
        m->nsecs > ME_MAX_SECS - SECTION_COUNT || m->secs[text_section].is_zerofill)
        return false;

    /* Match the virtual section layout computed by me_write_obj_plat. */
    uint64_t base = 0;
    for (int i = 0; i < m->nsecs; i++) {
        const MeSec *s = &m->secs[i];
        if (!strcmp(s->segname, "__DWARF")) {
            for (int j = 0; j < SECTION_COUNT; j++)
                if (!strcmp(s->sectname, names[j])) return false;
        }
        if (i > text_section) continue;
        if (s->align_p2 >= 32) return false;
        uint64_t align = UINT64_C(1) << s->align_p2;
        if (base > UINT64_MAX - (align - 1)) return false;
        base = me_align_up(base, align);
        if (s->len > UINT64_MAX - base) return false;
        if (i < text_section) base += s->len;
    }

    Buffer b[SECTION_COUNT] = {0};
    for (int i = 0; i < SECTION_COUNT; i++) {
        b[i].base = base;
        b[i].symbol_count = (unsigned)m->nsyms;
        b[i].ordinal = (unsigned)text_section + 1;
    }
    if (!encode_units(b, unit, 1, m->secs[text_section].len)) return false;
    for (int i = 0; i < SECTION_COUNT; i++) attach(m, &b[i], names[i]);
    return true;
}
