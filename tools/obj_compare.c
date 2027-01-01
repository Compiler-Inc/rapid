/*
 * obj_compare.c: our object against that of the stock compiler for the same source, symbol by symbol. Code is only
 * compared by name; records by their contents, where a reference counts by what it leads to and not by how it is made.
 *
 *     obj_compare [-a <allowed>] [-u] <ours.o> <stock.o>
 *
 * Each difference is a line: kind, symbol, detail, with tabs between them. Kinds:
 *     missing extra           a definition that only the stock object has, or only ours; ...-local for file-private ones
 *     linkage section size    of a symbol that both define
 *     content                 of a record that both define, and of records without a name behind it: the first place that differs
 *     place                   of a symbol inside a record: it stands elsewhere in it
 *     import-missing import   an undefined symbol that only the stock object has, or only ours
 *     import-weak             an undefined symbol that may be missing at run time in only one of them
 *     broken                  one of the objects does not pass the checks of gate.h
 *
 * A line of <allowed> is `kind pattern  # reason`, both with the wildcards of fnmatch; the reason has to be there.
 * -u also names the lines that allowed nothing. Exit status: 0 no other difference, 1 differences, 2 wrong use.
 *
 * Built from this file, one/gate_read.c, gate_reloc.c, gate_record.c, gate_code.c and compiler/arena.c.
 */
#include "gate_internal.h"

#include <fnmatch.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- Allowed differences ---- */

typedef struct Allowed { const char *kind, *pattern; uint32_t line, used; struct Allowed *next; } Allowed;

typedef struct Side {
    GateObj o;
    GateSpan *spans; uint32_t span_count;
    uint32_t **order;              /* per section: its relocations by address, both halves of a pair in their order */
    uint32_t *partner;             /* per span without a name: the span + 1 it was compared with */
} Side;

/* Two records without a name that one place of the record `symbol` leads to, still to be compared. */
typedef struct Behind {
    const GateSpan *ours, *stock;
    const char *symbol, *path;
    struct Behind *next;
} Behind;

typedef struct Compare {
    Arena arena;
    Allowed *allowed;
    Side ours, stock;
    Behind *behind, **behind_end;
    uint32_t differences, let_pass;
} Compare;

static void *need(void *p) {
    if (p) return p;
    fputs("obj_compare: out of memory\n", stderr);
    exit(2);
}

static char *text_of(Arena *arena, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static char *text_of(Arena *arena, const char *fmt, ...) {
    va_list args, again;
    va_start(args, fmt);
    va_copy(again, args);
    int n = vsnprintf(NULL, 0, fmt, args);
    char *s = need(arena_alloc(arena, (size_t)(n < 0 ? 0 : n) + 1u, 1));
    s[0] = '\0';
    if (n > 0) vsnprintf(s, (size_t)n + 1u, fmt, again);
    va_end(again);
    va_end(args);
    return s;
}

static void differ(Compare *c, const char *kind, const char *symbol, const char *detail) {
    for (Allowed *a = c->allowed; a; a = a->next)
        if (!fnmatch(a->kind, kind, 0) && !fnmatch(a->pattern, symbol, 0)) {
            a->used++;
            c->let_pass++;
            return;
        }
    c->differences++;
    printf("%s\t%s\t%s\n", kind, symbol, detail);
}

static char *read_whole(Arena *arena, const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    char *text = NULL;
    long n;
    if (f && !fseek(f, 0, SEEK_END) && (n = ftell(f)) >= 0) {
        rewind(f);
        text = need(arena_alloc_zero(arena, (size_t)n + 1u, 8));
        *size = fread(text, 1, (size_t)n, f);
    }
    if (f) fclose(f);
    if (!text) fprintf(stderr, "obj_compare: %s cannot be read\n", path);
    return text;
}

static bool read_allowed(Compare *c, const char *path) {
    size_t size = 0;
    char *text = read_whole(&c->arena, path, &size);
    if (!text) return false;
    Allowed **end = &c->allowed;
    uint32_t number = 0;
    for (char *line = text, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = '\0';
        number++;
        char *reason = strchr(line, '#');
        if (reason) *reason++ = '\0';
        char *rest = NULL, *kind = strtok_r(line, " \t", &rest), *pattern = kind ? strtok_r(NULL, " \t", &rest) : NULL;
        if (!kind) continue;
        if (!pattern || !reason || !reason[strspn(reason, " \t")] || strtok_r(NULL, " \t", &rest)) {
            fprintf(stderr, "%s:%u: expected `kind pattern  # reason`\n", path, number);
            return false;
        }
        Allowed *a = need(arena_alloc_zero(&c->arena, sizeof(*a), _Alignof(Allowed)));
        *a = (Allowed){.kind = kind, .pattern = pattern, .line = number};
        *end = a;
        end = &a->next;
    }
    return true;
}

/* ---- An object ---- */

static const GateSect *by_address_of;      /* for qsort, which passes no context */

static int by_address(const void *a, const void *b) {
    uint32_t i = *(const uint32_t *)a, j = *(const uint32_t *)b;
    int32_t x = gate_reloc(by_address_of, i).r_address, y = gate_reloc(by_address_of, j).r_address;
    if (x != y) return x < y ? -1 : 1;
    return i < j ? -1 : i > j;
}

static bool open_side(Compare *c, Side *side, const char *path) {
    size_t size = 0;
    const uint8_t *bytes = (const uint8_t *)read_whole(&c->arena, path, &size);
    GateWhy why = {.arena = &c->arena};
    if (!bytes) exit(2);
    bool ok = gate_read_object(&c->arena, bytes, size, &side->o, &why) &&
              gate_spans(&c->arena, &side->o, &side->spans, &side->span_count, &why) &&
              gate_check_relocations(&c->arena, &side->o, &why) &&
              gate_check_records(&side->o, side->spans, side->span_count, &why) &&
              gate_check_code(&c->arena, &side->o, side->spans, side->span_count, &why);
    if (!ok) {
        differ(c, "broken", why.symbol ? why.symbol : path, why.text);
        return false;
    }
    side->partner = need(arena_alloc_zero(&c->arena, (side->span_count + 1u) * sizeof(uint32_t), 4));
    side->order = need(arena_alloc_zero(&c->arena, (side->o.section_count + 1u) * sizeof(uint32_t *), 8));
    for (uint32_t i = 0; i < side->o.section_count; i++) {
        const GateSect *s = &side->o.sections[i];
        uint32_t *order = side->order[i] = need(arena_alloc(&c->arena, (s->reloc_count + 1u) * sizeof(uint32_t), 4));
        for (uint32_t k = 0; k < s->reloc_count; k++) order[k] = k;
        by_address_of = s;
        qsort(order, s->reloc_count, sizeof(*order), by_address);
    }
    return true;
}

/* The first relocation at or behind `at`. */
static uint32_t first_reloc(const Side *side, uint32_t section, uint32_t at) {
    const GateSect *s = &side->o.sections[section];
    uint32_t low = 0, high = s->reloc_count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2u;
        if ((uint32_t)gate_reloc(s, side->order[section][middle]).r_address < at) low = middle + 1u;
        else high = middle;
    }
    return low;
}

static const GateSpan *span_at(const Side *side, int32_t section, uint64_t at) {
    uint32_t low = 0, high = side->span_count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2u;
        const GateSpan *s = &side->spans[middle];
        if (s->section < section || (s->section == section && s->end <= at)) low = middle + 1u;
        else high = middle;
    }
    const GateSpan *s = low < side->span_count ? &side->spans[low] : NULL;
    return s && s->section == section && s->start <= at ? s : NULL;
}

/* ---- What a reference leads to, in words that both compilers' objects share ---- */

typedef struct Ref {
    uint32_t at, size;             /* the bytes it fills */
    uint32_t type;
    const char *target;
    const GateSpan *unnamed;       /* the record it leads into, if that has no name of its own */
} Ref;

enum { DEEPEST = 8 };
static bool next_ref(Compare *c, const Side *side, uint32_t section, uint32_t *k, int depth, Ref *out);

static bool is_text(const GateSect *s) {
    return (s->flags & SECTION_TYPE) == S_CSTRING_LITERALS || !strcmp(s->name, "__swift5_typeref") ||
           !strcmp(s->name, "__swift5_reflstr");
}

/* Up to the zero byte; behind a control character stand the four or eight bytes of a reference. */
static const char *spell(Compare *c, const Side *side, uint32_t section, uint32_t at, int depth) {
    const GateSect *s = &side->o.sections[section];
    const char *text = "\"";
    uint32_t run = at;
    for (;; at++) {
        uint8_t b = at < s->size ? s->data[at] : 0;
        bool ref = b >= 1 && b <= 0x1F && !strcmp(s->name, "__swift5_typeref");
        if (b && !ref) continue;
        text = text_of(&c->arena, "%s%.*s", text, (int)(at - run), (const char *)s->data + run);
        if (!b) return text_of(&c->arena, "%s\"", text);
        uint32_t k = first_reloc(side, section, at + 1u);
        Ref r = {0};
        bool found = depth < DEEPEST && next_ref(c, side, section, &k, depth + 1, &r) && r.at == at + 1u;
        text = text_of(&c->arena, "%s<%u %s>", text, b, found ? r.target : "?");
        at += b < 0x18 ? 4u : 8u;
        run = at + 1u;
    }
}

static const char *plain_or_null(const char *name) {
    static const char *const made_up[] = {"l_", "_l_one.", "ltmp", "L", "___unnamed_"};
    for (size_t i = 0; i < sizeof(made_up) / sizeof(*made_up); i++)
        if (!strncmp(name, made_up[i], strlen(made_up[i]))) return NULL;
    return name;
}

static const char *with_offset(Compare *c, const char *name, int64_t add) {
    return add ? text_of(&c->arena, "%s%+lld", name, (long long)add) : name;
}

static const char *place(Compare *c, const Side *side, int32_t section, int64_t at, int depth, const GateSpan **unnamed) {
    const GateSect *s = &side->o.sections[section];
    if (at < 0 || (uint64_t)at > s->size) return "outside";
    if (is_text(s) && s->data) return spell(c, side, (uint32_t)section, (uint32_t)at, depth);
    const GateSpan *span = span_at(side, section, (uint64_t)at);
    const char *name = span ? plain_or_null(span->symbol) : NULL;
    if (name) return with_offset(c, name, at - span->start);
    if (!span || s->code) return text_of(&c->arena, "somewhere in %s", s->name);
    *unnamed = span;
    return with_offset(c, text_of(&c->arena, "a record in %s", s->name), at - span->start);
}

static const char *lead_to(Compare *c, const Side *side, const GateSym *t, int64_t add, int depth, const GateSpan **unnamed) {
    if (!strncmp(t->name, "l_got.", 6)) return with_offset(c, text_of(&c->arena, "got _%s", t->name + 6), add);
    if (t->section < 0) return with_offset(c, t->name, add);
    if (!strncmp(t->name, "_got.", 5)) return with_offset(c, text_of(&c->arena, "got %s", t->name + 5), add);
    /* a symbol inside a record is one of two ways to say where it leads */
    const GateSpan *in = span_at(side, t->section, t->offset);
    if (is_text(&side->o.sections[t->section]) || !plain_or_null(t->name) || (in && in->start < t->offset && plain_or_null(in->symbol)))
        return place(c, side, t->section, (int64_t)t->offset + add, depth, unnamed);
    return with_offset(c, t->name, add);
}

static int64_t stored(const GateSect *s, uint32_t at, uint32_t size) {
    return size == 8 ? (int64_t)gate_u64(s, at) : (int64_t)(int32_t)gate_u32(s, at);
}

/* The reference that starts with relocation *k in the order of addresses; *k moves behind it. */
static bool next_ref(Compare *c, const Side *side, uint32_t section, uint32_t *k, int depth, Ref *out) {
    const GateSect *s = &side->o.sections[section];
    if (*k >= s->reloc_count) return false;
    struct relocation_info r = gate_reloc(s, side->order[section][(*k)++]);
    uint32_t at = (uint32_t)r.r_address, size = 1u << r.r_length;
    int64_t add = s->data && size >= 4 ? stored(s, at, size) : 0;
    *out = (Ref){.at = at, .size = size, .type = r.r_type, .target = "?"};
    if (r.r_type == ARM64_RELOC_SUBTRACTOR) {
        const GateSym *base = &side->o.symbols[r.r_symbolnum];
        r = gate_reloc(s, side->order[section][(*k)++]);
        if ((uint32_t)base->section != section) {
            out->target = text_of(&c->arena, "%s minus %s", side->o.symbols[r.r_symbolnum].name, base->name);
            return true;
        }
        add -= (int64_t)base->offset - at;
    }
    if (!r.r_extern) {
        const GateSect *to = &side->o.sections[r.r_symbolnum - 1u];
        out->target = place(c, side, (int32_t)r.r_symbolnum - 1, add - (int64_t)to->address, depth, &out->unnamed);
        return true;
    }
    const GateSym *t = &side->o.symbols[r.r_symbolnum];
    bool text = add == GATE_TEXT_OBJECT;
    /* what swiftc leaves in the bytes of a reference to a slot, which the linker does not read */
    if (text || (r.r_type == ARM64_RELOC_POINTER_TO_GOT && add == -(int64_t)(0x40000000 + at))) add = 0;
    out->target = r.r_type == ARM64_RELOC_POINTER_TO_GOT ? with_offset(c, text_of(&c->arena, "got %s", t->name), add)
                                                         : lead_to(c, side, t, add, depth, &out->unnamed);
    if (text) out->target = text_of(&c->arena, "text object of %s", out->target);
    return true;
}

/* ---- Records ---- */

/* The end of what is said there: zeros that only fill up to the next symbol are left out. */
static uint32_t meant_end(const Side *side, const GateSpan *a) {
    const GateSect *s = &side->o.sections[a->section];
    uint32_t end = a->end;
    if (!s->data) return end;
    uint32_t k = first_reloc(side, (uint32_t)a->section, end > 8u && end - 8u > a->start ? end - 8u : a->start), floor = a->start;
    for (; k < s->reloc_count; k++) {
        struct relocation_info r = gate_reloc(s, side->order[a->section][k]);
        if ((uint32_t)r.r_address >= end) break;
        floor = (uint32_t)r.r_address + (1u << r.r_length);
    }
    while (end > floor && a->end - end < 15u && !s->data[end - 1u]) end--;
    return end;
}

static uint32_t reloc_or_end(const Side *side, uint32_t section, uint32_t k, uint32_t end) {
    const GateSect *s = &side->o.sections[section];
    if (k >= s->reloc_count) return end;
    uint32_t at = (uint32_t)gate_reloc(s, side->order[section][k]).r_address;
    return at < end ? at : end;
}

/* Each pair once: that also ends a circle of records. */
static void look_behind(Compare *c, const Behind *at, uint32_t byte, const GateSpan *a, const GateSpan *b) {
    uint32_t i = (uint32_t)(a - c->ours.spans), j = (uint32_t)(b - c->stock.spans);
    if (c->ours.partner[i] == j + 1u || c->stock.partner[j] == i + 1u) return;
    if (!c->ours.partner[i]) c->ours.partner[i] = j + 1u;
    if (!c->stock.partner[j]) c->stock.partner[j] = i + 1u;
    Behind *next = need(arena_alloc_zero(&c->arena, sizeof(*next), _Alignof(Behind)));
    *next = (Behind){.ours = a, .stock = b, .symbol = at->symbol, 
                      .path = text_of(&c->arena, "%sbehind byte %u: ", *at->path ? "further " : "", byte)};
    *c->behind_end = next;
    c->behind_end = &next->next;
}

static void compare_sizes(Compare *c, const Behind *at) {
    const GateSpan *a = at->ours, *b = at->stock;
    uint32_t n = meant_end(&c->ours, a) - a->start, m = meant_end(&c->stock, b) - b->start;
    if (n > b->end - b->start || m > a->end - a->start)
        differ(c, "size", at->symbol, text_of(&c->arena, "%s%u, stock %u", at->path, a->end - a->start, b->end - b->start));
}

static void compare_contents(Compare *c, const Behind *both) {
    const GateSpan *a = both->ours, *b = both->stock;
    const char *name = both->symbol, *path = both->path;
    const GateSect *x = &c->ours.o.sections[a->section], *y = &c->stock.o.sections[b->section];
    uint32_t size = a->end - a->start < b->end - b->start ? a->end - a->start : b->end - b->start;
    uint32_t i = first_reloc(&c->ours, (uint32_t)a->section, a->start), j = first_reloc(&c->stock, (uint32_t)b->section, b->start);
    if (!x->data || !y->data) {
        if (!x->data != !y->data) differ(c, "content", name, text_of(&c->arena, "%sonly one of them has contents", path));
        return;
    }
    for (uint32_t at = 0; at < size;) {
        uint32_t next_a = reloc_or_end(&c->ours, (uint32_t)a->section, i, a->start + size) - a->start;
        uint32_t next_b = reloc_or_end(&c->stock, (uint32_t)b->section, j, b->start + size) - b->start;
        uint32_t next = next_a < next_b ? next_a : next_b;
        for (; at < next; at++)
            if (x->data[a->start + at] != y->data[b->start + at]) {
                differ(c, "content", name, text_of(&c->arena, "%sbyte %u: %u, stock %u", path, at, x->data[a->start + at],
                                                   y->data[b->start + at]));
                return;
            }
        if (at >= size) return;
        if (next_a != next_b) {
            differ(c, "content", name, text_of(&c->arena, "%sbyte %u: only %s has a reference", path, at, next_a < next_b ? "ours" : "stock"));
            return;
        }
        Ref p = {0}, q = {0};
        (void)next_ref(c, &c->ours, (uint32_t)a->section, &i, 0, &p);
        (void)next_ref(c, &c->stock, (uint32_t)b->section, &j, 0, &q);
        if (p.size != q.size || strcmp(p.target, q.target)) {
            differ(c, "content", name, text_of(&c->arena, "%sbyte %u: to %s, stock to %s", path, at, p.target, q.target));
            return;
        }
        if (p.unnamed && q.unnamed) look_behind(c, both, at, p.unnamed, q.unnamed);
        at += p.size;
    }
}

/* ---- Symbols ---- */

static const char *linkage(const GateSym *s) {
    if (!s->external) return "in this file only";
    if (s->hidden) return s->weak_def ? "module, many" : "module";
    return s->weak_def ? "all, many" : "all";
}

/* Inside which record, and how far from its start. */
static const char *place_of(Compare *c, const Side *side, const GateSym *s) {
    const GateSpan *span = span_at(side, s->section, s->offset);
    if (!span) return "nowhere";
    const char *name = plain_or_null(span->symbol);
    return text_of(&c->arena, "%s+%llu", name ? name : "a record without a name", (unsigned long long)(s->offset - span->start));
}

static void compare_symbol(Compare *c, const GateSym *a, const GateSym *b) {
    if (strcmp(linkage(a), linkage(b)))
        differ(c, "linkage", a->name, text_of(&c->arena, "%s, stock %s", linkage(a), linkage(b)));
    if (a->section < 0 || b->section < 0) return;
    const GateSect *x = &c->ours.o.sections[a->section], *y = &c->stock.o.sections[b->section];
    if (strcmp(x->segment, y->segment) || strcmp(x->name, y->name)) {
        differ(c, "section", a->name, text_of(&c->arena, "%s,%s, stock %s,%s", x->segment, x->name, y->segment, y->name));
        if (x->code != y->code) return;
    }
    if (x->code) return;
    if (a->alt_entry || b->alt_entry) {
        const char *p = place_of(c, &c->ours, a), *q = place_of(c, &c->stock, b);
        if (strcmp(p, q)) differ(c, "place", a->name, text_of(&c->arena, "%s, stock %s", p, q));
        return;
    }
    const GateSpan *p = span_at(&c->ours, a->section, a->offset), *q = span_at(&c->stock, b->section, b->offset);
    if (!p || !q || p->start != a->offset || q->start != b->offset) return;
    Behind both = {.ours = p, .stock = q, .symbol = a->name, .path = ""};
    compare_sizes(c, &both);
    compare_contents(c, &both);
}

static void only_there(Compare *c, const GateSym *s, bool ours) {
    if (s->section == -1) differ(c, ours ? "import" : "import-missing", s->name, "undefined");
    else if (s->external) differ(c, ours ? "extra" : "missing", s->name, linkage(s));
    else differ(c, ours ? "extra-local" : "missing-local", s->name, linkage(s));
}

static void compare_symbols(Compare *c) {
    for (uint32_t i = 0; i < c->ours.o.symbol_count; i++) {
        const GateSym *a = &c->ours.o.symbols[i], *b;
        if (!plain_or_null(a->name) || gate_symbol(&c->ours.o, a->name) != a) continue;
        b = gate_symbol(&c->stock.o, a->name);
        if (!b || (a->section == -1) != (b->section == -1)) only_there(c, a, true);
        else if (a->section != -1) compare_symbol(c, a, b);
        else if (a->weak_ref != b->weak_ref)
            differ(c, "import-weak", a->name, a->weak_ref ? "may be missing, stock has to be there" : "has to be there, stock may be missing");
    }
    for (uint32_t i = 0; i < c->stock.o.symbol_count; i++) {
        const GateSym *b = &c->stock.o.symbols[i], *a;
        if (!plain_or_null(b->name) || gate_symbol(&c->stock.o, b->name) != b) continue;
        a = gate_symbol(&c->ours.o, b->name);
        if (!a || (a->section == -1) != (b->section == -1)) only_there(c, b, false);
    }
}

int main(int argc, char **argv) {
    Compare c = {0};
    const char *paths[2] = {NULL, NULL}, *allowed = NULL;
    bool unused = false, wrong = false;
    int n = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-a") && i + 1 < argc) allowed = argv[++i];
        else if (!strcmp(argv[i], "-u")) unused = true;
        else if (n < 2 && argv[i][0] != '-') paths[n++] = argv[i];
        else wrong = true;
    }
    if (n != 2 || wrong) {
        fputs("use: obj_compare [-a <allowed>] [-u] <ours.o> <stock.o>\n", stderr);
        return 2;
    }
    arena_init(&c.arena, 0);
    if (allowed && !read_allowed(&c, allowed)) return 2;
    bool ours = open_side(&c, &c.ours, paths[0]), stock = open_side(&c, &c.stock, paths[1]);
    c.behind_end = &c.behind;
    if (ours && stock) compare_symbols(&c);
    for (const Behind *b = c.behind; b; b = b->next) {
        compare_sizes(&c, b);
        compare_contents(&c, b);
    }
    for (const Allowed *a = c.allowed; unused && a; a = a->next)
        if (!a->used) printf("unused\t%s %s\tline %u\n", a->kind, a->pattern, a->line);
    printf("%u differences, %u allowed\n", c.differences, c.let_pass);
    arena_free(&c.arena);
    return c.differences || !ours || !stock;
}
