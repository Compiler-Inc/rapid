/*
 * gate_record.c: a record is as long as the counts in it say. Sections that are lists are walked from end to end; single
 * records are known by the ending of their symbol. Nothing refers to the entries of a list that only the runtime reads, so
 * each needs a symbol that the linker may not take out.
 */
#include "gate_internal.h"
#include "macho_emit.h"

typedef struct Rec {
    const GateSect *s;
    uint32_t at, size;             /* of the span, with padding behind the record */
    const char *symbol;
    GateWhy *why;
} Rec;

static uint32_t word(const Rec *r, uint32_t offset) { return gate_u32(r->s, (uint64_t)r->at + offset); }
static uint32_t half(const Rec *r, uint32_t offset) {
    uint16_t v;
    memcpy(&v, r->s->data + r->at + offset, sizeof(v));
    return v;
}

static bool wrong_size(const Rec *r) { return gate_fail(r->why, r->symbol, "a record has another size than its counts say"); }

/* ---- Sections that are lists ---- */

/* The size of the entry that starts at `at`, 0 if it cannot be one. `left` bytes follow. */
typedef uint64_t (*EntrySize)(const GateSect *s, uint32_t at, uint32_t left);

static uint32_t u16_at(const GateSect *s, uint32_t at) { return gate_u32(s, at) & 0xFFFFu; }

static uint64_t field_entry(const GateSect *s, uint32_t at, uint32_t left) {
    if (left < 16) return 0;
    uint32_t kind = u16_at(s, at + 8), each = gate_u32(s, at + 8) >> 16;
    return kind <= 7 && each == 12 ? 16 + 12 * (uint64_t)gate_u32(s, at + 12) : 0;
}
static uint64_t assoc_entry(const GateSect *s, uint32_t at, uint32_t left) {
    return left >= 16 && gate_u32(s, at + 12) == 8 ? 16 + 8 * (uint64_t)gate_u32(s, at + 8) : 0;
}
static uint64_t builtin_entry(const GateSect *s, uint32_t at, uint32_t left) {
    (void)s, (void)at;
    return left >= 20 ? 20 : 0;
}
static uint64_t capture_entry(const GateSect *s, uint32_t at, uint32_t left) {
    return left >= 12 ? 12 + 4 * (uint64_t)gate_u32(s, at) + 8 * (uint64_t)gate_u32(s, at + 4) : 0;
}

/* `kept`: for each word of the section, whether a symbol stands there that stays with -dead_strip. */
static bool stays(const GateSect *s, const bool *kept, uint32_t at, GateWhy *why) {
    return (at % 4 == 0 && kept[at / 4]) || gate_fail(why, NULL, "%s has an entry that the linker may take out", s->name);
}

static bool walk(const GateSect *s, const bool *kept, EntrySize size_of, GateWhy *why) {
    uint32_t size = (uint32_t)s->size;
    for (uint32_t at = 0; at < size;) {
        uint64_t entry = size - at >= 4 ? size_of(s, at, size - at) : 0;
        if (!entry || entry > size - at) return gate_fail(why, NULL, "the entries of %s do not add up to its size", s->name);
        if (!stays(s, kept, at, why)) return false;
        at += (uint32_t)entry;
    }
    return true;
}

/* One pointer after the other, each with its relocation. */
static bool full_list(const GateSect *s, uint32_t entry, uint32_t relocs, GateWhy *why) {
    if (s->size % entry == 0 && s->reloc_count == s->size / entry * relocs) return true;
    return gate_fail(why, NULL, "%s has an entry that leads nowhere", s->name);
}

static bool relative_list(const GateSect *s, const bool *kept, GateWhy *why) {
    if (!full_list(s, 4, 2, why)) return false;
    for (uint32_t at = 0; at < s->size; at += 4)
        if (!stays(s, kept, at, why)) return false;
    return true;
}

static bool check_list(const GateSect *s, const bool *kept, GateWhy *why) {
    static const struct { const char *name; EntrySize size_of; } walks[] = {
        {"__swift5_fieldmd", field_entry}, {"__swift5_assocty", assoc_entry},
        {"__swift5_builtin", builtin_entry}, {"__swift5_capture", capture_entry},
    };
    static const char *const relative[] = {"__swift5_types", "__swift5_types2", "__swift5_protos", "__swift5_proto"};
    static const char *const absolute[] = {"__objc_classlist", "__objc_nlclslist", "__objc_catlist", "__objc_nlcatlist",
                                           "__objc_protolist", "__objc_selrefs", "__objc_classrefs", "__objc_protorefs",
                                           "__objc_stublist", "__objc_catlist2"};
    for (size_t i = 0; i < sizeof(walks) / sizeof(*walks); i++)
        if (!strcmp(s->name, walks[i].name)) return walk(s, kept, walks[i].size_of, why);
    for (size_t i = 0; i < sizeof(relative) / sizeof(*relative); i++)
        if (!strcmp(s->name, relative[i])) return relative_list(s, kept, why);
    for (size_t i = 0; i < sizeof(absolute) / sizeof(*absolute); i++)
        if (!strcmp(s->name, absolute[i])) return full_list(s, 8, 1, why);
    return true;
}

/* ---- Type and protocol descriptors ---- */

enum { KIND_PROTOCOL = 3, KIND_CLASS = 16, KIND_STRUCT = 17, KIND_ENUM = 18 };
enum { IS_GENERIC = 0x80, HAS_INVERSE = 0x20 };

typedef struct Sum { uint64_t size; bool known; } Sum;    /* known false: a part whose size this file does not know */

static bool room(const Rec *r, const Sum *n, uint32_t more) { return n->size + more <= r->size; }
static void round_up(Sum *n, uint32_t to) { n->size = (n->size + to - 1u) / to * to; }

/* The header of a generic type: counts, a byte for each parameter, requirements of 12 bytes. */
static bool add_generic(const Rec *r, Sum *n) {
    if (!room(r, n, 16)) return false;
    uint32_t at = (uint32_t)n->size;
    uint32_t params = half(r, at + 8), reqs = half(r, at + 10), flags = half(r, at + 14);
    n->size += 16u + params;
    round_up(n, 4);
    n->size += 12u * (uint64_t)reqs;
    if (flags) n->known = false;                                  /* packs, values */
    return true;
}

static void add_metadata_init(uint32_t flags, Sum *n) {
    uint32_t how = flags >> 16 & 3u;
    n->size += how == 1 ? 12 : how == 2 ? 4 : 0;
    if (how == 3) n->known = false;
}

/* `bit`: the table is there. Its length is the word at `count` of its header of `header` bytes. */
static bool add_table(const Rec *r, Sum *n, bool there, uint32_t header, uint32_t count, uint32_t entry) {
    if (!there) return true;
    if (!room(r, n, header)) return false;
    n->size += header + (uint64_t)entry * word(r, (uint32_t)n->size + count);
    return true;
}

static bool descriptor_size(const Rec *r, uint32_t flags, Sum *n) {
    uint32_t kind = flags & 0x1Fu, extra = flags >> 16;
    n->size = kind == KIND_CLASS ? 44 : 28;
    if (!room(r, n, 0)) return false;
    if ((flags & IS_GENERIC) && !add_generic(r, n)) return false;
    if (kind == KIND_CLASS && (extra & 0x2000u)) n->size += 4;    /* superclass of another module */
    add_metadata_init(flags, n);
    if (kind == KIND_CLASS) {
        if (!add_table(r, n, (extra & 0x8000u) != 0, 8, 4, 8)) return false;
        if (!add_table(r, n, (extra & 0x4000u) != 0, 4, 0, 12)) return false;
        if ((extra & 0x2000u) && (word(r, 28) & 1u)) n->size += 4;       /* the stub of a class behind it */
    }
    if (extra & 0x1FF8u & ~(kind == KIND_CLASS ? 0u : 0x1FF0u)) n->known = false;
    if (flags & HAS_INVERSE) n->size += 2;
    return true;
}

static bool check_descriptor(const Rec *r) {
    if (r->size < 28) return wrong_size(r);
    uint32_t flags = word(r, 0), kind = flags & 0x1Fu;
    if (kind < KIND_CLASS || kind > KIND_ENUM) return gate_fail(r->why, r->symbol, "a type descriptor has no known kind");
    Sum n = {.known = true};
    if (!descriptor_size(r, flags, &n)) return wrong_size(r);
    if (n.size == r->size || (n.size < r->size && !n.known)) return true;
    round_up(&n, 4);
    return n.size == r->size || wrong_size(r);
}

static bool check_protocol(const Rec *r) {
    if (r->size < 24) return wrong_size(r);
    if ((word(r, 0) & 0x1Fu) != KIND_PROTOCOL) return gate_fail(r->why, r->symbol, "a protocol descriptor has another kind");
    return 24 + 12 * (uint64_t)word(r, 12) + 8 * (uint64_t)word(r, 16) == r->size || wrong_size(r);
}

/* ---- Conformance descriptors ---- */

enum { IS_RETROACTIVE = 1 << 6, HAS_RESILIENT_WITNESSES = 1 << 16, HAS_GENERIC_TABLE = 1 << 17, HAS_ACTOR = 1 << 19 };
enum { KNOWN_CONF_BITS = 0x38 | IS_RETROACTIVE | 0xFF00 | HAS_RESILIENT_WITNESSES | HAS_GENERIC_TABLE | HAS_ACTOR };

/* What fills a section up to the next record is zero and shorter than the largest alignment. */
static bool is_filled_up(const Rec *r, uint64_t size) {
    if (size > r->size || r->size - size >= 16) return false;
    for (uint32_t i = (uint32_t)size; i < r->size; i++)
        if (r->s->data[r->at + i]) return false;
    return true;
}

static bool check_conformance(const Rec *r) {
    if (r->size < 16) return wrong_size(r);
    uint32_t flags = word(r, 12);
    Sum n = {.size = 16, .known = !(flags & ~(uint32_t)KNOWN_CONF_BITS)};
    if (flags & IS_RETROACTIVE) n.size += 4;
    n.size += 12u * (uint64_t)(flags >> 8 & 0xFFu);
    if (!n.known) return n.size <= r->size || wrong_size(r);
    if (!add_table(r, &n, (flags & HAS_RESILIENT_WITNESSES) != 0, 4, 0, 8)) return wrong_size(r);
    if (flags & HAS_GENERIC_TABLE) n.size += 12;
    if (flags & HAS_ACTOR) n.size += 8;
    return is_filled_up(r, n.size) || wrong_size(r);
}

/* ---- Objective-C lists ---- */

/* `entsize, count` and then the entries. The low bits of the first word are marks. */
static bool check_objc_list(const Rec *r, uint32_t entry) {
    if (r->size < 8 || (word(r, 0) & 0xFFFCu) != entry) return wrong_size(r);
    uint64_t size = 8 + (uint64_t)entry * word(r, 4);
    return (size <= r->size && r->size - size < 8) || wrong_size(r);
}

/* ---- */

static bool ends(const char *name, const char *with) {
    size_t n = strlen(name), k = strlen(with);
    return n >= k && !memcmp(name + n - k, with, k);
}
static bool starts(const char *name, const char *with) { return !strncmp(name, with, strlen(with)); }

static bool check_record(const Rec *r) {
    const char *name = r->symbol;
    if (!strcmp(r->s->name, "__constg_swiftt")) {
        if (!starts(name, "_$s")) return true;
        if (ends(name, "Mn")) return check_descriptor(r);
        return ends(name, "Mp") ? check_protocol(r) : true;
    }
    if (starts(name, "_$s") && ends(name, "Tu") && !strcmp(r->s->name, "__const"))
        return (r->size >= 8 && r->size < 24) || wrong_size(r);
    if (starts(name, "_$s") && ends(name, "Mc") && !strcmp(r->s->name, "__const")) return check_conformance(r);
    if (strcmp(r->s->name, "__objc_const")) return true;
    if (starts(name, "__INSTANCE_METHODS_") || starts(name, "__CLASS_METHODS_")) return check_objc_list(r, 24);
    if (starts(name, "__IVARS_")) return check_objc_list(r, 32);
    if (starts(name, "__PROPERTIES_") || starts(name, "__CLASS_PROPERTIES_")) return check_objc_list(r, 16);
    if (starts(name, "__DATA_") || starts(name, "__METACLASS_DATA_")) return (r->size >= 72 && r->size < 88) || wrong_size(r);
    return true;
}

static const bool *kept_words(Arena *arena, const GateObj *o, uint32_t section) {
    const uint64_t size = o->sections[section].size;
    bool *kept = ARENA_ALLOC_N(arena, bool, size / 4 + 1);
    for (uint32_t i = 0; i < o->symbol_count; i++) {
        const GateSym *s = &o->symbols[i];
        if (s->section == (int32_t)section && s->kept && s->offset < size && s->offset % 4 == 0) kept[s->offset / 4] = true;
    }
    return kept;
}

bool gate_check_records(const GateObj *o, const GateSpan *spans, uint32_t count, GateWhy *why) {
    for (uint32_t i = 0; i < o->section_count; i++) {
        const GateSect *s = &o->sections[i];
        /* by the name alone, as check_list goes: a damaged object may have the section in another segment */
        const bool *kept = me_is_runtime_list("__TEXT", s->name) ? kept_words(why->arena, o, i) : NULL;
        if (s->data && !check_list(s, kept, why)) return false;
    }
    for (uint32_t i = 0; i < count; i++) {
        const GateSect *s = &o->sections[spans[i].section];
        if (spans[i].code || !spans[i].symbol || !s->data) continue;
        Rec r = {.s = s, .at = spans[i].start, .size = spans[i].end - spans[i].start, .symbol = spans[i].symbol, .why = why};
        if (!check_record(&r)) return false;
    }
    return true;
}
