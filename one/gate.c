/*
 * gate.c: the last look at an object, once in the builder and once in its bytes. See gate.h for what is checked and
 * gate_expected.c for where the list of expected symbols comes from.
 */
#include "dcl_image.h"
#include "gate_expected.h"
#include "gate_internal.h"

typedef struct Gate {
    OneCx *cx;
    const EmModule *em;            /* NULL: an object from elsewhere */
    const GateIndex *index;
    GateObj o;
    GateSpan *spans; uint32_t span_count;
    GateWhy why;
} Gate;

static bool refuse(Gate *g, OneWhy why, const char *symbol, const char *text) {
    const char *before = g->cx->symbol;
    if (symbol) g->cx->symbol = symbol;
    (void)one_refuse(g->cx, ONE_OBJECT, why, ONE_CAP_BASE, one_no_loc(), "%s%s%s", text,
                     symbol && !strstr(text, symbol) ? ": " : "", symbol && !strstr(text, symbol) ? symbol : "");
    g->cx->symbol = before;
    return false;
}

static bool settle(Gate *g, bool ok) {
    return ok || refuse(g, ONE_WHY_BUG, g->why.symbol, g->why.text ? g->why.text : "the object is damaged");
}

/* ---- The builder as an object ---- */

static bool is_debug(const MeSec *s) {
    return (s->flags & S_ATTR_DEBUG) || !strcmp(s->segname, "__LD") || !strcmp(s->sectname, "__eh_frame");
}

static void view_sections(GateObj *o, Arena *arena, const MeBuilder *me) {
    uint64_t at = 0;
    o->section_count = (uint32_t)me->nsecs;
    o->sections = ONE_NEW_N(arena, GateSect, o->section_count + 1u);
    for (uint32_t i = 0; i < o->section_count; i++) {
        const MeSec *in = &me->secs[i];
        GateSect *s = &o->sections[i];
        memcpy(s->segment, in->segname, sizeof(s->segment));
        memcpy(s->name, in->sectname, sizeof(s->name));
        uint64_t mask = (UINT64_C(1) << (in->align_p2 & 31u)) - 1u;
        at = (at + mask) & ~mask;
        s->address = at;
        s->size = in->len;
        s->data = in->is_zerofill ? NULL : in->data;
        s->flags = in->flags;
        s->align = in->align_p2;
        s->relocs = (const uint8_t *)in->rels;
        s->reloc_count = (uint32_t)in->nrels;
        s->code = (in->flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS)) != 0;
        s->debug = is_debug(in);
        at += in->len;
    }
}

static bool view_symbols(GateObj *o, Arena *arena, const MeBuilder *me, GateWhy *why) {
    o->symbol_count = (uint32_t)me->nsyms;
    o->symbols = ONE_NEW_N(arena, GateSym, me->nsyms + 1u);
    for (uint32_t i = 0; i < o->symbol_count; i++) {
        const MeSym *in = &me->syms[i];
        bool defined = in->sec_idx >= 0;
        if (in->sec_idx >= me->nsecs || (defined && in->sec_off > me->secs[in->sec_idx].len))
            return gate_fail(why, in->name, "a symbol lies outside its section");
        o->symbols[i] = (GateSym){.name = in->name, .section = defined ? in->sec_idx : -1, .offset = in->sec_off,
                                  .external = in->is_ext || !defined, .hidden = in->is_private_ext,
                                  .weak_def = in->is_weak_def, .weak_ref = in->is_weak_ref, .alt_entry = in->is_alt_entry,
                                  .kept = me_is_kept(me, in)};
    }
    if (!gate_index_symbols(arena, o)) return gate_fail(why, NULL, "out of memory");
    return !o->twice || gate_fail(why, o->twice, "a symbol that other files see is there twice");
}

static bool view_builder(GateObj *o, Arena *arena, const MeBuilder *me, GateWhy *why) {
    memset(o, 0, sizeof(*o));
    o->built = true;
    view_sections(o, arena, me);
    struct data_in_code_entry *in_code = ONE_NEW_N(arena, struct data_in_code_entry, me->nranges + 1u);
    for (size_t i = 0; i < me->nranges; i++) {
        in_code[i] = me->ranges[i].entry;
        in_code[i].offset += (uint32_t)o->sections[me->ranges[i].section].address;
    }
    o->in_code = in_code;
    o->in_code_count = (uint32_t)me->nranges;
    return view_symbols(o, arena, me, why);
}

/* ---- What lies where ---- */

static int by_place(const void *a, const void *b) {
    const GateSpan *x = a, *y = b;
    if (x->section != y->section) return x->section < y->section ? -1 : 1;
    if (x->start != y->start) return x->start < y->start ? -1 : 1;
    return x->end < y->end ? -1 : x->end > y->end;
}

static const char *plain(const char *name) { return name[0] == '_' ? name + 1 : name; }

static bool range_fits(Gate *g, const EmRange *r) {
    if (r->section < 0 || (uint32_t)r->section >= g->o.section_count || r->start >= r->end ||
        r->end > g->o.sections[r->section].size)
        return gate_fail(&g->why, r->symbol, "a range lies outside its section");
    if ((r->kind == EM_RANGE_PAD) != !r->symbol) return gate_fail(&g->why, r->symbol, "a range has no name, or padding has one");
    if (r->kind == EM_RANGE_CODE && !g->o.sections[r->section].code)
        return gate_fail(&g->why, r->symbol, "a function lies outside code");
    return true;
}

/* Ranges in order, and for each section whether they fill it. */
static bool sort_ranges(Gate *g, GateSpan *spans, uint32_t count, bool *full) {
    uint32_t *end = ONE_NEW_N(g->cx->arena, uint32_t, g->o.section_count + 1u);
    qsort(spans, count, sizeof(*spans), by_place);
    for (uint32_t i = 0; i < g->o.section_count; i++) full[i] = true;
    for (uint32_t i = 0; i < count; i++) {
        const GateSpan *s = &spans[i];
        if (s->start < end[s->section]) {
            const GateSect *in = &g->o.sections[s->section];
            const char *before = i && spans[i - 1].symbol ? spans[i - 1].symbol : "padding";
            return gate_fail(&g->why, s->symbol, "two ranges overlap: %.16s, %s at %u behind %s until %u", in->name,
                             s->symbol ? s->symbol : "padding", s->start, before, end[s->section]);
        }
        if (s->start > end[s->section]) full[s->section] = false;
        end[s->section] = s->end;
    }
    for (uint32_t i = 0; i < g->o.section_count; i++) {
        if (end[i] != g->o.sections[i].size) full[i] = false;
        if (g->o.sections[i].code && !full[i]) return gate_fail(&g->why, NULL, "nobody says what a part of the code is");
    }
    return true;
}

static bool starts_span(const GateSpan *spans, uint32_t count, int32_t section, uint64_t offset) {
    uint32_t low = 0, high = count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2u;
        const GateSpan *s = &spans[middle];
        if (s->section == section && s->start == offset) return s->symbol != NULL;
        if (s->section < section || (s->section == section && s->start < offset)) low = middle + 1u;
        else high = middle;
    }
    return false;
}

/* A function has its own range, and a range carries the name of what starts there. Only a label of the file itself may stand
 * inside a function. */
static bool names_agree(Gate *g, const GateSpan *spans, uint32_t count) {
    for (uint32_t i = 0; i < g->o.symbol_count; i++) {
        const GateSym *s = &g->o.symbols[i];
        if (s->section < 0 || (s->alt_entry && !s->external) || !g->o.sections[s->section].code) continue;
        if (!starts_span(spans, count, s->section, s->offset))
            return gate_fail(&g->why, s->name, "a function starts inside another one");
    }
    for (uint32_t i = 0; i < count; i++) {
        const GateSpan *r = &spans[i];
        if (!r->code || !r->symbol || r->resume) continue;
        const GateSym *s = gate_symbol(&g->o, r->symbol);
        if (!s) s = gate_symbol(&g->o, one_printf(g->cx->arena, "_%s", r->symbol));
        if (!s || s->section != r->section || s->offset != r->start)
            return gate_fail(&g->why, r->symbol, "a range has the name of something else");
    }
    return true;
}

/* Our own objects: what the writers said. Sections of data that nobody described go by their symbols. */
static bool spans_of_module(Gate *g) {
    Arena *arena = g->cx->arena;
    uint32_t count = g->em->ranges.count, from_symbols;
    GateSpan *said = ONE_NEW_N(arena, GateSpan, count + 1u), *found;
    for (uint32_t i = 0; i < count; i++) {
        const EmRange *r = &g->em->ranges.items[i];
        if (!range_fits(g, r)) return false;
        said[i] = (GateSpan){.section = r->section, .start = r->start, .end = r->end, .symbol = r->symbol, .strict = true,
                             .code = g->o.sections[r->section].code && r->kind != EM_RANGE_DATA, .resume = r->resume};
    }
    bool *full = ONE_NEW_N(arena, bool, g->o.section_count + 1u);
    if (!sort_ranges(g, said, count, full) || !names_agree(g, said, count) ||
        !gate_spans(arena, &g->o, &found, &from_symbols, &g->why))
        return false;
    g->spans = ONE_NEW_N(arena, GateSpan, count + from_symbols + 1u);
    for (uint32_t i = 0; i < count; i++)
        if (full[said[i].section]) g->spans[g->span_count++] = said[i];
    for (uint32_t i = 0; i < from_symbols; i++)
        if (!full[found[i].section]) g->spans[g->span_count++] = found[i];
    return true;
}

/* ---- Symbols that have to be there ---- */

static bool is_shared(IrLinkage l) { return l == IR_SHARED || l == IR_PUBLIC_NON_ABI; }

/* Such a function is never weak, see linkage_of in em_async.c. */
static bool is_async(const Gate *g, const char *symbol) {
    const size_t n = strlen(symbol);
    const GateSym *record = gate_symbol(&g->o, one_printf(g->cx->scratch, "_%sTu", symbol));
    return (record && record->section != -1) || (n > 2 && !strcmp(symbol + n - 2, "Tu"));
}

static bool check_promise(Gate *g, const GateSymbol *want) {
    const GateSym *s = gate_symbol(&g->o, one_printf(g->cx->scratch, "_%s", want->symbol));
    if (!s || s->section == -1) return refuse(g, ONE_WHY_BUG, want->symbol, one_printf(g->cx->arena, "missing: %s", want->what));
    bool hidden = want->linkage != IR_PUBLIC;
    bool either = want->what == gate_private_in_table;
    const bool async = is_async(g, want->symbol), weak = is_shared(want->linkage) && !async;
    const bool visible = want->linkage != IR_PRIVATE && (!async || want->linkage != IR_SHARED);
    if (s->external != visible || (visible && s->hidden != hidden) || (s->weak_def != weak && !either))
        return refuse(g, ONE_WHY_BUG, want->symbol, one_printf(g->cx->arena, "seen by the wrong files: %s", want->what));
    bool code = s->section >= 0 && g->o.sections[s->section].code;
    if (s->section < 0 || code != (want->kind == GATE_FUNCTION))
        return refuse(g, ONE_WHY_BUG, want->symbol, one_printf(g->cx->arena, "in the wrong section: %s", want->what));
    if (want->kind != GATE_STORAGE && s->offset >= g->o.sections[s->section].size)
        return refuse(g, ONE_WHY_BUG, want->symbol, one_printf(g->cx->arena, "nothing behind the symbol: %s", want->what));
    return true;
}

/* The stock compiler shows these too, and nobody outside the file uses them. */
static bool is_harmless(const char *name) {
    static const char *const endings[] = {"fE", "fETo", "pfP", "pfF"};
    size_t n = strlen(name);
    for (size_t i = 0; i < sizeof(endings) / sizeof(*endings); i++) {
        size_t k = strlen(endings[i]);
        if (n > k && !strncmp(name, "$s", 2) && !strcmp(name + n - k, endings[i])) return true;
    }
    return false;
}

static bool check_extra(Gate *g, const GateSym *s) {
    const GateSymbol *known = gate_find(g->index, plain(s->name));
    if (s->weak_def && is_async(g, plain(s->name)))
        return refuse(g, ONE_WHY_BUG, s->name, "an async function whose code and frame size the linker may take from two objects");
    if (s->hidden && s->weak_def) return true;                    /* a shared helper */
    if (known && (g->cx->whole_object || known->file == g->cx->file)) return true;
    if (known) return refuse(g, ONE_WHY_BUG, s->name, "a symbol that belongs to another file");
    return (s->hidden && is_harmless(plain(s->name))) || refuse(g, ONE_WHY_BUG, s->name, "a symbol that nobody expects is seen by other files");
}

static bool check_defined(Gate *g) {
    uint32_t count;
    bool ok = true;
    const GateSymbol *want;
    if (!gate_required(g->cx, g->index, &want, &count)) return false;
    for (uint32_t i = 0; i < count; i++) ok = check_promise(g, &want[i]) && ok;
    for (uint32_t i = 0; i < g->o.symbol_count; i++)
        if (g->o.symbols[i].section != -1 && g->o.symbols[i].external) ok = check_extra(g, &g->o.symbols[i]) && ok;
    return ok;
}

/* ---- Symbols from elsewhere ---- */

/* What the IR says about an undefined symbol; MAY_BE_MISSING: it has to be a weak import. The program may bring a C function
 * itself, so FROM_C is no matter for the lists of the libraries. OF_LIBRARY: the list of the SDK that has it has to be right
 * about it, whatever else the module imports. */
enum { NOT_EXPLAINED = 0, EXPLAINED = 1, MAY_BE_MISSING = 2, FROM_C = 4, OF_LIBRARY = 8 };

static uint8_t from_declaration(Gate *g, IrLinkage linkage, const Dcl *d) {
    if (!d) return NOT_EXPLAINED;
    /* the name stands in the source, so there is nothing that a list could correct; whoever links has to bring it */
    if (gate_declared_only(d)) return EXPLAINED | FROM_C;
    DclReach reach = dcl_reach(g->cx, d);
    if (reach != DCL_EXTERNAL && reach != DCL_C && reach != DCL_BACK_DEPLOY && reach != DCL_OBJC) return NOT_EXPLAINED;
    bool newer = dcl_introduced(g->cx, d) > g->cx->options->min_os || linkage == IR_EXTERNAL_WEAK;
    return (uint8_t)(EXPLAINED | (newer ? MAY_BE_MISSING : 0) | (reach == DCL_C || reach == DCL_OBJC ? FROM_C : 0) |
                     (dcl_image_has_exports_of(g->cx, d) ? OF_LIBRARY : 0));
}

static void explain(Gate *g, uint8_t *said, const char *name, IrLinkage linkage, const Dcl *d) {
    const GateSym *s = gate_symbol(&g->o, one_printf(g->cx->scratch, "_%s", name));
    if (s && s->section == -1) said[s - g->o.symbols] = from_declaration(g, linkage, d);
}

/* From version 26 on all systems count alike; before that the table speaks of iOS only. The runtime of iOS 15.4 was measured
 * on macOS too: there it came with 12.3. */
static bool runtime_may_lack(const Gate *g, uint32_t introduced) {
    const OneOptions *o = g->cx->options;
    bool ios = o->platform == PLATFORM_IOS || o->platform == PLATFORM_IOSSIMULATOR;
    if (introduced == (15u << 16 | 4u << 8) && !ios) introduced = 12u << 16 | 3u << 8;
    else if (introduced == GATE_AS_NEW_AS_SDK || (introduced && !ios && o->min_os < 26u << 16)) introduced = o->sdk_version;
    return introduced > o->min_os;
}

/* Here it is known what older systems lack, so the builder learns it here; the look at the bytes finds it written. */
static bool allow_missing(Gate *g, const GateSym *s, const char *name) {
    if (!g->o.built) return refuse(g, ONE_WHY_BUG, name, "a symbol that older systems do not have needs a weak import");
    g->em->me->syms[s - g->o.symbols].is_weak_ref = true;
    return true;
}

static bool check_import(Gate *g, const GateSym *s, uint8_t how) {
    const char *name = plain(s->name);
    const GateSymbol *known = gate_find(g->index, name);
    if (known) return (!g->cx->whole_object && known->file != g->cx->file) ||
                      refuse(g, ONE_WHY_BUG, name, "a symbol of this object is not defined");
    uint32_t introduced = 0;
    if (gate_is_runtime(name, &introduced)) {
        how = runtime_may_lack(g, introduced) ? MAY_BE_MISSING : EXPLAINED;
    } else if (!(how & FROM_C)) {
        /* the lists come first: a declaration that exists may still have been given a wrong name */
        GateExport e = gate_library_symbol(g->cx, name, &introduced);
        if (e == GATE_EXPORT_NO && !gate_knows_all(g->index))
            return refuse(g, ONE_WHY_UNKNOWN, name, "a symbol that no library has, and the symbols of some files are not known");
        if (e == GATE_EXPORT_NO) return refuse(g, ONE_WHY_BUG, name, "a symbol that no file and no library has");
        if (e == GATE_EXPORT_UNKNOWN && (how & OF_LIBRARY) && !gate_library_lists(g->cx, name))
            return refuse(g, ONE_WHY_BUG, name, "a symbol that its library does not have");
        if (e == GATE_EXPORT_UNKNOWN && how == NOT_EXPLAINED)
            return refuse(g, ONE_WHY_UNKNOWN, name, one_printf(g->cx->arena, "it is not known whether a library has the symbol %s", name));
        if (e == GATE_EXPORT_YES && introduced > g->cx->options->min_os) how |= MAY_BE_MISSING;
    }
    return !(how & MAY_BE_MISSING) || s->weak_ref || allow_missing(g, s, name);
}

static bool check_undefined(Gate *g) {
    uint8_t *said = ONE_NEW_N(g->cx->arena, uint8_t, g->o.symbol_count + 1u);
    const IrModule *ir = g->em->ir;
    for (uint32_t i = 0; ir && i < ir->funcs.count; i++) {
        const IrFunc *f = ir->funcs.items[i];
        if (f->is_declaration) explain(g, said, f->symbol, f->linkage, f->decl);
    }
    for (uint32_t i = 0; ir && i < ir->globals.count; i++) {
        const IrGlobal *v = ir->globals.items[i];
        if (v->is_declaration) explain(g, said, v->symbol, v->linkage, v->decl);
    }
    bool ok = true;
    for (uint32_t i = 0; i < g->o.symbol_count; i++)
        if (g->o.symbols[i].section == -1) ok = check_import(g, &g->o.symbols[i], said[i]) && ok;
    return ok;
}

/* ---- */

static bool check_contents(Gate *g) {
    Arena *arena = g->cx->arena;
    bool ok = gate_check_relocations(arena, &g->o, &g->why) &&
              (g->em ? spans_of_module(g) : gate_spans(arena, &g->o, &g->spans, &g->span_count, &g->why)) &&
              gate_check_records(&g->o, g->spans, g->span_count, &g->why) &&
              gate_check_code(arena, &g->o, g->spans, g->span_count, &g->why);
    return settle(g, ok);
}

static bool check_symbols(Gate *g) {
    g->index = gate_index(g->cx);
    if (!g->index) return false;                                 /* has said why */
    bool ok = check_defined(g);
    return check_undefined(g) && ok;
}

bool gate_check(EmModule *em) {
    OneCx *cx = em->cx;
    Gate g = {.cx = cx, .em = em, .why.arena = cx->arena};
    if (em->body_open) return refuse(&g, ONE_WHY_BUG, NULL, "a function is not finished");
    const char *error = me_error(em->me);
    if (error) return refuse(&g, ONE_WHY_BUG, NULL, error);
    if (!settle(&g, view_builder(&g.o, cx->arena, em->me, &g.why))) return false;
    return check_contents(&g) && check_symbols(&g);
}

/* The writer keeps the order of the sections; it may add some for debugging behind them. */
static bool check_written(Gate *g) {
    const MeBuilder *me = g->em->me;
    if (g->o.section_count < (uint32_t)me->nsecs) return gate_fail(&g->why, NULL, "a section was not written");
    for (int i = 0; i < me->nsecs; i++) {
        const MeSec *in = &me->secs[i];
        const GateSect *s = &g->o.sections[i];
        if (strcmp(s->name, in->sectname) || s->size != in->len || s->reloc_count != in->nrels)
            return gate_fail(&g->why, NULL, "a section was written with another size or other relocations");
    }
    const OneOptions *options = g->cx->options;
    if (options->platform && (g->o.platform != options->platform || g->o.min_os != options->min_os))
        return gate_fail(&g->why, NULL, "the object is for another platform or system version");
    return true;
}

bool gate_check_object(OneCx *cx, const EmModule *em, const uint8_t *bytes, size_t size) {
    Gate g = {.cx = cx, .em = em, .why.arena = cx->arena};
    if (!settle(&g, gate_read_object(cx->arena, bytes, size, &g.o, &g.why) && (!em || check_written(&g)))) return false;
    return check_contents(&g) && (!em || check_symbols(&g));
}

bool gate_check_promises(OneCx *cx, const uint8_t *bytes, size_t size) {
    Gate g = {.cx = cx, .index = gate_index(cx), .why.arena = cx->arena};
    return g.index && settle(&g, gate_read_object(cx->arena, bytes, size, &g.o, &g.why)) && check_defined(&g);
}
