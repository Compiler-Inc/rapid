/*
 * test_damage.c: a small object passes both looks of the gate; each kind of damage is found, in the builder and in the
 * bytes. The promises are written down here, so that nothing but the gate itself is tested.
 */
#define gate_index told_index
#define gate_find told_find
#define gate_of_file told_of_file
#define gate_knows_file told_knows_file
#define gate_knows_all told_knows_all
#define gate_check tested_check
#define gate_check_object tested_check_object
#define gate_check_promises tested_check_promises
#define gate_library_symbol told_image_symbol
#define dcl_reach told_reach
#define dcl_introduced told_introduced
#include "gate.c"

#include "check.h"
#include "world.h"

/* ---- What is promised ---- */

static GateSymbol promises[] = {
    {"$s1M1fyyF", IR_PUBLIC, GATE_FUNCTION, 0, "function", 0},
    {"$s1M1gyyF", IR_HIDDEN, GATE_FUNCTION, 0, "function", 0},
    {"$s1M1AVMn", IR_PUBLIC, GATE_RECORD, 0, "type descriptor", 0},
    {"$s1M1vSivp", IR_HIDDEN, GATE_STORAGE, 0, "global variable", 0},
    {"$s1M1hyyF", IR_HIDDEN, GATE_FUNCTION, 1, "function", 0},      /* of another file */
};
enum { OURS = 4, ALL = 5 };

bool told_knows_file(OneCx *cx, const GateIndex *g, uint32_t file) { (void)cx; (void)g; (void)file; return true; }
bool told_knows_all(const GateIndex *g) { (void)g; return true; }
const GateIndex *told_index(OneCx *cx) { (void)cx; return (const GateIndex *)(const void *)promises; }
const GateSymbol *told_find(const GateIndex *g, const char *symbol) {
    (void)g;
    for (int i = 0; i < ALL; i++)
        if (!strcmp(promises[i].symbol, symbol)) return &promises[i];
    return NULL;
}
const GateSymbol *told_of_file(const GateIndex *g, uint32_t file, uint32_t *count) {
    (void)g;
    *count = file ? ALL - OURS : OURS;
    return file ? promises + OURS : promises;
}
GateExport told_image_symbol(OneCx *cx, const char *symbol, uint32_t *introduced) {
    (void)cx;
    *introduced = !strcmp(symbol, "$s3Lib5neweryyF") ? 27u << 16 : 0;
    if (!strncmp(symbol, "$s3Lib", 6)) return GATE_EXPORT_YES;
    return !strncmp(symbol, "$s3Bad", 6) ? GATE_EXPORT_NO : GATE_EXPORT_UNKNOWN;
}

DclReach told_reach(OneCx *cx, const Dcl *d) { (void)cx; return d->id ? DCL_C : DCL_EXTERNAL; }
uint32_t told_introduced(OneCx *cx, const Dcl *d) { (void)cx, (void)d; return 0; }

/* ---- Looking ---- */

static bool look_at_bytes(World *w) {
    size_t size = 0;
    uint8_t *bytes = bytes_of(w, &size);
    return bytes && tested_check_object(w->cx, &w->em, bytes, size);
}

static bool said(const World *w, const char *what) {
    for (uint32_t i = 0; i < w->cx->refusals.count; i++)
        if (strstr(w->cx->refusals.items[i].text, what)) return true;
    fprintf(stderr, "    expected \"%s\", got %u reasons\n", what, w->cx->refusals.count);
    for (uint32_t i = 0; i < w->cx->refusals.count; i++) fprintf(stderr, "    %s\n", w->cx->refusals.items[i].text);
    return false;
}

static uint32_t *word_at(World *w, int section, size_t at) { return (uint32_t *)(void *)(w->me.secs[section].data + at); }
static struct relocation_info *reloc_of(World *w, int section, uint32_t type, uint32_t number) {
    MeSec *s = &w->me.secs[section];
    for (size_t i = 0; i < s->nrels; i++)
        if (s->rels[i].r_type == type && !number--) return &s->rels[i];
    return NULL;
}
static MeSym *symbol_in(World *w, const char *name) { return &w->me.syms[me_find_sym(&w->me, name)]; }

/* ---- Damage ---- */

static void lose_function(World *w) { symbol_in(w, "_$s1M1gyyF")->name[6] = 'x'; w->em.ranges.items[2].symbol = "_$s1M1xyyF"; }
static void hide_public(World *w) { symbol_in(w, "_$s1M1fyyF")->is_private_ext = true; }
static void show_hidden(World *w) { symbol_in(w, "_$s1M1gyyF")->is_private_ext = false; }
static void keep_local(World *w) { symbol_in(w, "_$s1M1AVMn")->is_ext = false; }
static void make_weak(World *w) { symbol_in(w, "_$s1M1gyyF")->is_weak_def = true; }
static void wrong_section(World *w) { symbol_in(w, "_$s1M1vSivp")->sec_idx = w->text; symbol_in(w, "_$s1M1vSivp")->sec_off = w->g; }
static void unexpected(World *w) { me_def(&w->me, "_$s1M5otheryyF", w->text, w->g, true, false, false); }
static void of_other_file(World *w) { me_def(&w->me, "_$s1M1hyyF", w->text, w->g, true, false, true); }
static void unknown_import(World *w) { me_emit_ptr(&w->me, w->data, "_$s3Odd1xyyF"); }
static void no_library(World *w) { me_emit_ptr(&w->me, w->data, "_$s3Bad1xyyF"); }

static void reloc_outside(World *w) { reloc_of(w, w->data, ARM64_RELOC_UNSIGNED, 0)->r_address = 64; }
static void reloc_twice(World *w) {
    struct relocation_info r = *reloc_of(w, w->data, ARM64_RELOC_UNSIGNED, 0);
    me_add_reloc(&w->me, w->data, (uint32_t)r.r_address, (int)r.r_symbolnum, 0, 3, 1, ARM64_RELOC_UNSIGNED);
}
static void reloc_wrong_word(World *w) { reloc_of(w, w->text, ARM64_RELOC_BRANCH26, 0)->r_address = (int32_t)w->f + 20; }
static void reloc_wrong_kind(World *w) { reloc_of(w, w->text, ARM64_RELOC_PAGE21, 0)->r_type = ARM64_RELOC_GOT_LOAD_PAGEOFF12; }
static void reloc_unaligned(World *w) { me_emit_u32(&w->me, w->data, 0); me_emit_ptr(&w->me, w->data, "_$s1M1AVMn"); }
static void pointer_in_text(World *w) {
    size_t at = me_emit_u64(&w->me, w->records, 0);
    me_add_reloc(&w->me, w->records, (uint32_t)at + 4u, me_sym(&w->me, "_$s1M1AVMn"), 0, 2, 1, ARM64_RELOC_UNSIGNED);
}
static void pair_other_place(World *w) { reloc_of(w, w->records, ARM64_RELOC_UNSIGNED, 1)->r_address += 4; }
static void pair_other_half(World *w) { reloc_of(w, w->records, ARM64_RELOC_UNSIGNED, 1)->r_type = ARM64_RELOC_SUBTRACTOR; }
static void pair_lost(World *w) { w->me.secs[w->types].nrels--; }
static void pair_far(World *w) { *word_at(w, w->records, w->descriptor + 4) = 4096; }
static void pair_undefined_base(World *w) {
    reloc_of(w, w->records, ARM64_RELOC_SUBTRACTOR, 0)->r_symbolnum = (uint32_t)me_undef(&w->me, "_swift_retain") & 0xFFFFFFu;
}
static void call_into_data(World *w) {
    reloc_of(w, w->text, ARM64_RELOC_BRANCH26, 1)->r_symbolnum = (uint32_t)me_find_sym(&w->me, "_$s1M1AVMn") & 0xFFFFFFu;
}

static void branch_out(World *w) { *word_at(w, w->text, w->f) = 0xB4000000u | 7u << 5; }
static void branch_back(World *w) { *word_at(w, w->text, w->f) = 0x54000000u | 0x7FFFFu << 5; }
static void branch_empty(World *w) { *word_at(w, w->text, w->f) = 0xB4000000u; }
static void call_alone(World *w) { *word_at(w, w->text, w->f) = 0x94000002u; }
static void page_alone(World *w) { *word_at(w, w->text, w->f) = 0x90000000u; }
static void hole(World *w) { *word_at(w, w->text, w->f) = 0; }
static void no_end(World *w) { *word_at(w, w->text, w->f + 20) = NOP; }
static void odd_padding(World *w) { *word_at(w, w->text, w->f + 24) = RETURN; }

static void ranges_overlap(World *w) { w->em.ranges.items[1].start -= 4; }
static void ranges_gap(World *w) { w->em.ranges.items[1] = w->em.ranges.items[2]; w->em.ranges.count = 2; }
static void range_too_long(World *w) { w->em.ranges.items[2].end += 4; }
static void range_other_name(World *w) { w->em.ranges.items[2].symbol = "_$s1M1fyyF"; }
static void range_swallows(World *w) { w->em.ranges.items[0].end = w->em.ranges.items[2].end; w->em.ranges.count = 1; }

static void record_short(World *w) { *word_at(w, w->records, w->descriptor) = 0x51u | 0x10000u; }
static void record_kind(World *w) { *word_at(w, w->records, w->descriptor) = 0x4Fu; }
static void list_loose(World *w) { me_emit_u32(&w->me, w->types, 0); }
static void list_dropped(World *w) { w->me.secs[w->types].is_runtime_list = false; }

static void name_twice(World *w) { symbol_in(w, "_$s1M1gyyF")->name[6] = 'f'; }
static void label_inside(World *w) {
    int label = me_def(&w->me, "_$s1M1gyyFTo", w->text, w->f + 4, true, false, true);
    w->me.syms[label].is_alt_entry = true;
}
static void load_between(World *w) { *word_at(w, w->text, w->f + 16) = 0xF9400000u; }       /* 8 bytes of a record aligned to 4 */
static void conformance(World *w, uint32_t flags, uint32_t words) {
    int s = me_sec(&w->me, "__TEXT", "__const", 2, 0);
    me_def_here(&w->me, "_$s1M1AVAA1PAAMc", s, false, false, false);
    for (int i = 0; i < 3; i++) relative(w, s, "_$s1M1AVMn");
    me_emit_u32(&w->me, s, flags);
    for (uint32_t i = 0; i < words; i++) me_emit_u32(&w->me, s, 1);
}
static void conformance_short(World *w) { conformance(w, 1u << 17, 2); }
static void conformance_long(World *w) { conformance(w, 0, 1); }
static void conformance_conditions(World *w) { conformance(w, 2u << 8, 3); }
static void conformance_witnesses(World *w) { conformance(w, 1u << 16, 2); }

static const struct { const char *name; void (*damage)(World *); const char *text; } kinds[] = {
#define K(damage, text) {#damage, damage, text}
    K(lose_function, "missing: function"), K(hide_public, "seen by the wrong files: function"),
    K(show_hidden, "seen by the wrong files: function"), K(keep_local, "seen by the wrong files: type descriptor"),
    K(make_weak, "seen by the wrong files: function"), K(wrong_section, "in the wrong section: global variable"),
    K(unexpected, "nobody expects"), K(of_other_file, "belongs to another file"),
    K(unknown_import, "not known whether a library"), K(no_library, "no file and no library"),
    K(reloc_outside, "outside its section"), K(reloc_twice, "the same bytes"), K(reloc_wrong_word, "cannot hold it"),
    K(reloc_wrong_kind, "form that does not exist"), K(reloc_unaligned, "not aligned"),
    K(pointer_in_text, "cut to four bytes"), K(pair_other_place, "second half of a relative pointer"),
    K(pair_other_half, "second half of a relative pointer"), K(pair_lost, "lacks its second half"),
    K(pair_far, "outside the section of its target"), K(pair_undefined_base, "starts from something that is not defined"),
    K(call_into_data, "a call leads to data"), K(branch_out, "leaves its function"), K(branch_back, "leaves its function"),
    K(branch_empty, "never given its goal"), K(call_alone, "a call has no relocation"),
    K(page_alone, "without a relocation"), K(hole, "never written"), K(no_end, "has no end"),
    K(odd_padding, "padding between functions"), K(ranges_overlap, "overlap"), K(ranges_gap, "nobody says"),
    K(range_too_long, "outside its section"), K(range_other_name, "name of something else"),
    K(range_swallows, "starts inside another one"), K(record_short, "another size than its counts"),
    K(record_kind, "no known kind"), K(list_loose, "leads nowhere"), K(list_dropped, "the linker may take out"), K(name_twice, "is there twice"),
    K(label_inside, "starts inside another one"), K(load_between, "not aligned for it"),
    K(conformance_short, "another size than its counts"), K(conformance_long, "another size than its counts"),
    K(conformance_conditions, "another size than its counts"), K(conformance_witnesses, "another size than its counts"),
#undef K
};

static void damaged_builders(void) {
    for (size_t i = 0; i < sizeof(kinds) / sizeof(*kinds); i++) {
        World w;
        make(&w);
        kinds[i].damage(&w);
        bool found = CHECK(!tested_check(&w.em)) && CHECK(said(&w, kinds[i].text));
        w.cx->refusals.count = 0;
        size_t size = 0;
        /* a writer that refuses the damage is as good; what it lets through is found in the bytes */
        const uint8_t *bytes = bytes_of(&w, &size);
        found = (!bytes || CHECK(!tested_check_object(w.cx, &w.em, bytes, size))) && found;
        if (!found) fprintf(stderr, "    damage: %s\n", kinds[i].name);
        drop(&w);
    }
}

static void whole_object(void) {
    World w;
    make(&w);
    if (!CHECK(tested_check(&w.em)) || !CHECK(look_at_bytes(&w)))
        for (uint32_t i = 0; i < w.cx->refusals.count; i++)
            fprintf(stderr, "    %s %s\n", w.cx->refusals.items[i].text, w.cx->refusals.items[i].symbol);
    make_weak(&w);
    promises[1].what = gate_private_in_table;
    CHECK(tested_check(&w.em) && look_at_bytes(&w));
    promises[1].what = "function";
    w.me.syms[me_find_sym(&w.me, "_$s1M1gyyF")].is_weak_def = false;
    w.em.body_open = true;
    CHECK(!tested_check(&w.em) && said(&w, "not finished"));
    drop(&w);
}

/* Records of the right size pass; so does a symbol at the end of its section only if it stands for memory without bytes. */
static void right_sizes(void) {
    static const struct { uint32_t flags, words; } good[] = {{0, 0}, {1u << 17, 3}, {1u << 16, 3}, {2u << 8, 6}, {1u << 6 | 1u << 19, 3}};
    World w;
    for (size_t i = 0; i < sizeof(good) / sizeof(*good); i++) {
        make(&w);
        conformance(&w, good[i].flags, good[i].words);
        if (!CHECK(tested_check(&w.em) && look_at_bytes(&w))) fprintf(stderr, "    record %zu\n", i);
        drop(&w);
    }
    make(&w);
    symbol_in(&w, "_$s1M1vSivp")->sec_off += 8;
    CHECK(tested_check(&w.em));
    promises[3].kind = GATE_RECORD;
    CHECK(!tested_check(&w.em) && said(&w, "nothing behind the symbol"));
    promises[3].kind = GATE_STORAGE;
    drop(&w);
}

/* A declaration explains an import, unless the lists of the libraries say that there is no such name. */
static void declared_imports(void) {
    static const struct { const char *symbol; uint32_t id; bool good; } imports[] = {
        {"$s3Odd1xyyF", 0, true}, {"$s3Bad1xyyF", 0, false}, {"$s3Bad1xyyF", 1, true},
    };
    for (size_t i = 0; i < sizeof(imports) / sizeof(*imports); i++) {
        World w;
        make(&w);
        me_emit_ptr(&w.me, w.data, one_printf(w.cx->arena, "_%s", imports[i].symbol));
        Dcl decl = {.kind = DCL_FUNC, .id = imports[i].id};
        IrFunc func = {.symbol = imports[i].symbol, .linkage = IR_EXTERNAL, .decl = &decl, .is_declaration = true};
        IrModule ir = {0};
        *ONE_PUSH(w.cx->arena, &ir.funcs) = &func;
        w.em.ir = &ir;
        CHECK(tested_check(&w.em) == imports[i].good);
        drop(&w);
    }
}

/* The entry of the symbol table with that name, in the bytes. */
static size_t entry_of(const uint8_t *bytes, const char *name) {
    struct mach_header_64 h;
    struct load_command c;
    struct symtab_command t = {0};
    memcpy(&h, bytes, sizeof(h));
    for (size_t at = sizeof(h), i = 0; i < h.ncmds; i++, at += c.cmdsize) {
        memcpy(&c, bytes + at, sizeof(c));
        if (c.cmd == LC_SYMTAB) memcpy(&t, bytes + at, sizeof(t));
    }
    for (uint32_t i = 0; i < t.nsyms; i++) {
        struct nlist_64 s;
        size_t at = t.symoff + i * sizeof(s);
        memcpy(&s, bytes + at, sizeof(s));
        if (!strcmp((const char *)bytes + t.stroff + s.n_un.n_strx, name)) return at;
    }
    return 0;
}

/* Only the bytes say whether an import may be missing at run time. */
static void weak_import(const char *symbol, uint32_t platform, uint32_t min_os, bool strong) {
    World w;
    make(&w);
    OneOptions *options = (OneOptions *)(uintptr_t)w.cx->options;
    options->platform = platform;
    options->min_os = min_os;
    options->sdk_version = 27u << 16 | 3u << 8;
    me_emit_ptr(&w.me, w.data, symbol);
    CHECK(tested_check(&w.em));
    size_t size = 0;
    uint8_t *bytes = bytes_of(&w, &size);
    size_t at = bytes ? entry_of(bytes, symbol) : 0;
    if (CHECK(at != 0)) {
        struct nlist_64 s;
        memcpy(&s, bytes + at, sizeof(s));
        if (!CHECK(((s.n_desc & N_WEAK_REF) == 0) == strong)) fprintf(stderr, "    %s\n", symbol);
        CHECK(tested_check_object(w.cx, &w.em, bytes, size));
        s.n_desc = 0;
        memcpy(bytes + at, &s, sizeof(s));
        bool passed = tested_check_object(w.cx, &w.em, bytes, size);
        if (!CHECK(passed == strong && (strong || said(&w, "needs a weak import")))) fprintf(stderr, "    %s\n", symbol);
        w.cx->refusals.count = 0;
        s.n_desc = N_WEAK_REF;
        memcpy(bytes + at, &s, sizeof(s));
        CHECK(tested_check_object(w.cx, &w.em, bytes, size));
    }
    drop(&w);
}

static void weak_imports(void) {
    enum { SIMULATOR = PLATFORM_IOSSIMULATOR };
    static const struct { const char *symbol; uint32_t platform, min_os; bool strong; } imports[] = {
        {"_$s3Lib5neweryyF", SIMULATOR, 26u << 16, false},
        {"_swift_task_isCancelledWithFlags", SIMULATOR, 26u << 16, false},
        {"_swift_task_isCancelledWithFlags", SIMULATOR, 27u << 16, true},
        {"_swift_coroFrameAlloc", SIMULATOR, 17u << 16, false},
        {"_swift_coroFrameAlloc", SIMULATOR, 26u << 16, true},
        {"_swift_release", SIMULATOR, 17u << 16, true},
        {"_swift_task_create", SIMULATOR, 14u << 16, false},
        {"_swift_task_create", SIMULATOR, 15u << 16, true},
        {"_swift_task_create", PLATFORM_MACOS, 15u << 16, false},      /* the table speaks of iOS */
        {"_swift_task_immediate", SIMULATOR, 26u << 16, false},        /* only known to be in the SDK */
    };
    for (size_t i = 0; i < sizeof(imports) / sizeof(*imports); i++)
        weak_import(imports[i].symbol, imports[i].platform, imports[i].min_os, imports[i].strong);
}


/* A file that is cut off or has any byte changed gives an answer and never reads outside. */
static void broken_files(void) {
    World w;
    make(&w);
    size_t size = 0;
    const uint8_t *bytes = bytes_of(&w, &size);
    CHECK(bytes != NULL);
    uint32_t refused = 0;
    for (size_t cut = 0; bytes && cut < size; cut++) {
        uint8_t *part = malloc(cut ? cut : 1);      /* of its exact size, for the sanitizer */
        memcpy(part, bytes, cut);
        refused += !tested_check_object(w.cx, &w.em, part, cut);
        free(part);
        w.cx->refusals.count = 0;
    }
    CHECK(refused == size);
    uint8_t *copy = malloc(size);
    for (size_t at = 0; bytes && at < size; at++)
        for (unsigned mask = 1; mask < 256; mask = mask * 2u + 1u) {
            memcpy(copy, bytes, size);
            copy[at] ^= (uint8_t)mask;
            (void)tested_check_object(w.cx, &w.em, copy, size);
            (void)tested_check_object(w.cx, NULL, copy, size);
            w.cx->refusals.count = 0;
        }
    free(copy);
    drop(&w);
}

int main(void) {
    whole_object();
    damaged_builders();
    right_sizes();
    declared_imports();
    weak_imports();
    broken_files();
    return check_done("damaged objects");
}
