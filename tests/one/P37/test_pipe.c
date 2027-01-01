/*
 * test_pipe.c: the order of the stages, with stages that only pretend. Each does its part of `plan`, can be told to
 * fail, and writes down that it ran. The core, the parser and the object writer are the real ones.
 *
 * The sources under test are included, with the names of the stages and of the queue changed to those of this file. So
 * the test stays what it is when the real stages are linked in.
 */
#define one_choose_branches fake_one_choose_branches
#define one_normal_forms fake_one_normal_forms
#define dcl_add_headers fake_dcl_add_headers
#define dcl_open_images fake_dcl_open_images
#define module_image_prepare fake_module_image_prepare
#define dcl_add_names fake_dcl_add_names
#define one_expand_decls fake_one_expand_decls
#define one_expand_verify fake_one_expand_verify
#define dcl_add_members fake_dcl_add_members
#define dcl_infer_all fake_dcl_infer_all
#define one_check_derived fake_one_check_derived
#define dcl_names_hold fake_dcl_names_hold
#define dcl_table_new fake_dcl_table_new
#define gate_index fake_gate_index
#define gate_check fake_gate_check
#define gate_check_object fake_gate_check_object
#define tq_check_file fake_tq_check_file
#define tq_close fake_tq_close
#define tq_found_no_error fake_tq_found_no_error
#define ck_marks fake_ck_marks
#define ck_local_names fake_ck_local_names
#define ck_file fake_ck_file
#define ck_written fake_ck_written
#define tt_build_file fake_tt_build_file
#define tt_verify_file fake_tt_verify_file
#define one_scan_caps fake_one_scan_caps
#define race_declarations fake_race_declarations
#define race_attributes fake_race_attributes
#define race_bodies fake_race_bodies
#define ir_region_pass fake_ir_region_pass
#define ir_module_new fake_ir_module_new
#define ir_find_func fake_ir_find_func
#define lw_file fake_lw_file
#define ir_verify_func fake_ir_verify_func
#define ir_init_pass fake_ir_init_pass
#define em_module_new fake_em_module_new
#define em_function fake_em_function
#define em_global fake_em_global
#define em_finish fake_em_finish
#define rec_objc_protocols fake_rec_objc_protocols
#define rec_properties fake_rec_properties
#define rec_objc_categories fake_rec_objc_categories
#define rq_new fake_rq_new
#define rq_count fake_rq_count
#define rq_item fake_rq_item
#define rq_run_ir fake_rq_run_ir
#define rq_run_write fake_rq_run_write
#define rq_makers fake_rq_makers

#define pipe_open tested_pipe_open
#define pipe_close tested_pipe_close
#define pipe_prepare_partitions tested_pipe_prepare_partitions
#define pipe_emit_file tested_pipe_emit_file
#define pipe_report_to tested_pipe_report_to
#define pipe_run_begin tested_pipe_run_begin
#define pipe_run_source tested_pipe_run_source
#define pipe_run_tree tested_pipe_run_tree
#define pipe_run_ir tested_pipe_run_ir
#define pipe_run_write tested_pipe_run_write
#define pipe_run_end tested_pipe_run_end
#define pipe_reasons tested_pipe_reasons
#define pipe_record tested_pipe_record

#include "../../../one/pipe.c"
#include "../../../one/pipe_report.c"

#include "check.h"

#include <dirent.h>
#include <sys/stat.h>

/* ---- What the stages do ---- */

typedef enum Fault { NO_FAULT = 0, WITH_REASON, WITHOUT_REASON } Fault;

static struct {
    const char *failing;               /* name of the stage function */
    Fault fault;
    const char *also;                  /* a later stage, fails because of that and says nothing */
    uint32_t file;                     /* for the steps of opening: the file it fails for */
    uint32_t functions, thunks;        /* made by lowering; asked for by the first function when it is emitted */
    bool records;                      /* every thunk asks for a box, every box for one more thunk, up to `thunks` */
    bool stuck;                        /* a request is never made and never refused */
    bool forwarders;                   /* writing a box adds a function that is no request of its own, and a global */
    int uses_in_all;                   /* capability that inference notes for the module; -1: none */
    bool late_body;                    /* emission gives a body to a function that was a declaration */
    bool same_symbol;                  /* the second function takes the symbol of the first */
    int uses;                          /* capability that expansion notes for `file`; -1: none */
    const char *race;                  /* the stage that finds a data race */
} plan;

static char ran[1u << 16];             /* names of the stages in the order they ran */
static uint32_t verified, initialized, emitted, thunk_count;

static void reset(void) {
    memset(&plan, 0, sizeof(plan));
    plan.functions = 3;
    plan.uses = plan.uses_in_all = -1;
    ran[0] = '\0';
    verified = initialized = emitted = thunk_count = 0;
}

static bool silent;                    /* do not write down what ran */

static bool pretend(OneCx *cx, const char *stage) {
    if (!silent) {
        strlcat(ran, stage, sizeof(ran));
        strlcat(ran, " ", sizeof(ran));
    }
    if (plan.also && !strcmp(plan.also, stage)) return false;
    if (!plan.fault || strcmp(plan.failing, stage) || (cx->file != ONE_NO_FILE && cx->file != plan.file)) return true;
    if (plan.fault == WITH_REASON) one_refuse(cx, ONE_CHECK, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, one_no_loc(), "told to");
    return false;
}

bool one_choose_branches(OneCx *cx, SourceFile *file) { return file && pretend(cx, "branches"); }
void one_normal_forms(OneCx *cx, SourceFile *file) { if (file) (void)pretend(cx, "forms"); }
bool dcl_add_headers(OneCx *cx) { return pretend(cx, "headers"); }
bool dcl_open_images(OneCx *cx) { return pretend(cx, "images"); }
bool dcl_add_names(OneCx *cx, SourceFile *file, uint32_t index) { return file && index == cx->file && pretend(cx, "names"); }
bool one_expand_decls(OneCx *cx, SourceFile *file, uint32_t index) {
    if (plan.uses >= 0 && index == plan.file) cx->cap_used[plan.uses] = 1;
    return file && pretend(cx, "expand");
}
bool one_expand_verify(OneCx *cx, const SourceFile *file) { return file && pretend(cx, "expanded"); }
bool dcl_add_members(OneCx *cx, SourceFile *file, uint32_t index) { return file && index == cx->file && pretend(cx, "members"); }
bool dcl_infer_all(OneCx *cx) {
    if (plan.uses_in_all >= 0) cx->cap_used[plan.uses_in_all] = 1;
    return pretend(cx, "infer");
}
bool one_check_derived(OneCx *cx) { (void)cx; return true; }
bool dcl_names_hold(OneCx *cx) { (void)cx; return true; }
const GateIndex *gate_index(OneCx *cx) { return pretend(cx, "index") ? (const GateIndex *)(const void *)cx : NULL; }

DclTable *dcl_table_new(Arena *arena) { (void)arena; return NULL; }

static TqApi answers;
/* The rules for declarations say what is wrong with a program; they do not decide what runs. */
void ck_marks(OneCx *cx, SourceFile *source) { (void)cx, (void)source; }
void ck_local_names(OneCx *cx, SourceFile *source) { (void)cx, (void)source; }
bool ck_file(OneCx *cx) { (void)cx; return true; }
void ck_written(OneCx *cx) { (void)cx; }

const TqApi *tq_check_file(OneCx *cx) { return pretend(cx, "check") ? &answers : NULL; }
bool tq_found_no_error(OneCx *cx) { (void)cx; return true; }
void tq_close(OneCx *cx) { (void)cx; }
TtFile *tt_build_file(OneCx *cx, const struct TqApi *tq) {
    return tq && pretend(cx, "build") ? ONE_NEW(cx->arena, TtFile) : NULL;
}
bool tt_verify_file(OneCx *cx, TtFile *file) { return file && pretend(cx, "tree"); }
bool one_scan_caps(OneCx *cx, const struct TtFile *file) { return file && pretend(cx, "scan"); }
static bool pretend_race(OneCx *cx, const char *stage) {
    if (plan.race && !strcmp(plan.race, stage)) { cx->has_race = true; return one_refuse(cx, ONE_TREE, ONE_WHY_SOURCE, ONE_CAP_ISOLATION, one_no_loc(), "a race"); }
    return pretend(cx, stage);
}
bool race_declarations(OneCx *cx, const TtFile *file) { return file && pretend_race(cx, "declared"); }
bool race_attributes(OneCx *cx, const TtFile *file) { return file && pretend_race(cx, "attributes"); }
bool race_bodies(OneCx *cx, const TtFile *file) { return file && pretend_race(cx, "bodies"); }

/* Keep the lookup table in the same arena as the module. A later run can reuse its address. */
typedef struct {
    IrModule ir;
    IrFunc **slots;
    uint32_t cap;
    uint32_t indexed;
} TestModule;

static uint32_t func_hash(const char *s) {
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) h = (h ^ *p) * 16777619u;
    return h;
}

IrModule *ir_module_new(OneCx *cx) {
    TestModule *module = ONE_NEW(cx->arena, TestModule);
    module->ir.cx = cx;
    return &module->ir;
}
IrFunc *ir_find_func(IrModule *m, const char *symbol) {
    if (!m->funcs.count) return NULL;
    TestModule *module = (TestModule *)m;
    if (module->indexed > m->funcs.count) {
        module->slots = NULL;
        module->cap = 0;
        module->indexed = 0;
    }
    if (module->indexed < m->funcs.count) {
        if ((m->funcs.count + 1u) * 2u > module->cap) {
            uint32_t cap = module->cap ? module->cap : 64u;
            while ((m->funcs.count + 1u) * 2u > cap) cap *= 2u;
            module->slots = ONE_NEW_N(m->cx->arena, IrFunc *, cap);
            module->cap = cap;
            module->indexed = 0;
        }
        uint32_t mask = module->cap - 1u;
        for (uint32_t i = module->indexed; i < m->funcs.count; i++) {
            IrFunc *f = m->funcs.items[i];
            uint32_t slot = func_hash(f->symbol) & mask;
            while (module->slots[slot] && strcmp(module->slots[slot]->symbol, f->symbol))
                slot = (slot + 1u) & mask;
            if (!module->slots[slot]) module->slots[slot] = f;
        }
        module->indexed = m->funcs.count;
    }
    uint32_t mask = module->cap - 1u;
    uint32_t slot = func_hash(symbol) & mask;
    while (module->slots[slot]) {
        if (!strcmp(module->slots[slot]->symbol, symbol)) return module->slots[slot];
        slot = (slot + 1u) & mask;
    }
    return NULL;
}
static IrFunc *add_func(IrModule *m, const char *symbol, bool is_declaration) {
    IrFunc *f = ONE_NEW(m->cx->arena, IrFunc);
    *f = (IrFunc){.symbol = symbol, .is_declaration = is_declaration, .module = m, .id = m->funcs.count};
    *ONE_PUSH(m->cx->arena, &m->funcs) = f;
    return f;
}
bool lw_file(IrModule *m, const TtFile *file) {
    if (!file || !pretend(m->cx, "lower")) return false;
    for (uint32_t i = 0; i < plan.functions; i++) add_func(m, one_printf(m->cx->arena, "f%u", i), false);
    add_func(m, "elsewhere", true);
    return true;
}
bool ir_verify_func(IrModule *m, IrFunc *f) {
    verified++;
    return f && pretend(m->cx, f->stage == IR_RAW ? "raw" : "canonical");
}
bool ir_init_pass(IrModule *m, IrFunc *f) {
    initialized++;
    f->stage = IR_CANONICAL;
    return pretend(m->cx, "init");
}
bool ir_region_pass(IrModule *m, IrFunc *f) { return f && f->stage == IR_CANONICAL && pretend_race(m->cx, "regions"); }

/* Requests: a thunk is a function that somebody needs, a box is a record. */
struct Rq { ONE_VEC(RqItem *) items; uint32_t next_ir, next_write; };

Rq *rq_new(OneCx *cx) { return ONE_NEW(cx->arena, Rq); }
uint32_t rq_count(const Rq *q) { return q->items.count; }
const RqItem *rq_item(const Rq *q, uint32_t i) { return q->items.items[i]; }

static void need(OneCx *cx, RqKind kind, const char *symbol) {
    RqItem *item = ONE_NEW(cx->arena, RqItem);
    *item = (RqItem){.key = {.kind = kind}, .symbol = symbol};
    *ONE_PUSH(cx->arena, &cx->requests->items) = item;
}
static void need_thunk(OneCx *cx) {
    need(cx, RQ_CURRY_THUNK, one_printf(cx->arena, "thunk%u", thunk_count++));
}
static bool make_thunk(IrModule *m, RqItem *item) {
    if (!pretend(m->cx, "thunk")) return false;
    add_func(m, item->symbol, false);
    if (plan.records) need(m->cx, RQ_BOX, "box");
    return true;
}
static bool write_box(EmModule *em, RqItem *item) {
    if (!pretend(em->cx, "box") || !item->symbol) return false;
    if (thunk_count < plan.thunks) need_thunk(em->cx);
    if (plan.forwarders) {
        add_func(em->ir, one_printf(em->cx->arena, "forwarder%u", em->ir->funcs.count), false);
        *ONE_PUSH(em->cx->arena, &em->ir->globals) = ONE_NEW(em->cx->arena, IrGlobal);
    }
    return true;
}
const RqMaker rq_makers[RQ_KIND_COUNT] = {
    [RQ_CURRY_THUNK] = {make_thunk, NULL, ONE_CAP_BASE}, [RQ_BOX] = {NULL, write_box, ONE_CAP_BASE},
};

static bool work_off(OneCx *cx, uint32_t *next, IrModule *m, EmModule *em) {
    bool ok = true;
    for (; !plan.stuck && *next < cx->requests->items.count; ++*next) {
        RqItem *item = cx->requests->items.items[*next];
        const RqMaker *maker = &rq_makers[item->key.kind];
        if (m ? !maker->make_ir : !maker->write) continue;
        bool made = m ? maker->make_ir(m, item) : maker->write(em, item);
        item->state = made ? RQ_DONE : RQ_FAILED;
        ok = ok && made;
    }
    return ok;
}
bool rq_run_ir(IrModule *m) { return work_off(m->cx, &m->cx->requests->next_ir, m, NULL); }
bool rq_run_write(EmModule *em, bool *more) {
    bool ok = work_off(em->cx, &em->cx->requests->next_write, NULL, em);
    *more = true;                      /* the pipeline finds out by itself */
    return ok;
}

EmModule *em_module_new(OneCx *cx, IrModule *ir, CgModule *cg) {
    if (!pretend(cx, "module")) return NULL;
    EmModule *em = ONE_NEW(cx->arena, EmModule);
    *em = (EmModule){.cx = cx, .ir = ir, .cg = cg, .me = &cg->me};
    return em;
}
bool em_function(EmModule *em, IrFunc *f) {
    if (!pretend(em->cx, "function")) return false;
    int text = me_sec(em->me, "__TEXT", "__text", 2, S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS);
    uint32_t ret = 0xd65f03c0u;
    me_def_here(em->me, one_printf(em->cx->arena, "_%s", f->symbol), text, true, false, false);
    me_emit(em->me, text, &ret, sizeof(ret));
    if (plan.same_symbol && emitted) me_def_here(em->me, one_printf(em->cx->arena, "_%s", em->ir->funcs.items[0]->symbol), text, true, false, false);
    if (!emitted++ && plan.thunks) need_thunk(em->cx);
    if (plan.late_body) ir_find_func(em->ir, "elsewhere")->is_declaration = false;
    return true;
}
bool em_global(EmModule *em, IrGlobal *g) { return g && pretend(em->cx, "global"); }
bool rec_objc_protocols(EmModule *em) { return pretend(em->cx, "protocols"); }
bool rec_objc_categories(EmModule *em) { return pretend(em->cx, "categories"); }
bool rec_properties(EmModule *em) { return em != NULL; }
bool em_finish(EmModule *em) { return pretend(em->cx, "finish"); }
bool gate_check(EmModule *em) { return pretend(em->cx, "gate"); }
bool module_image_prepare(OneCx *cx, OneModuleOutput *out) { return out && pretend(cx, "image"); }
bool gate_check_object(OneCx *cx, const EmModule *em, const uint8_t *bytes, size_t size) {
    uint32_t magic = 0;
    if (size >= 4) memcpy(&magic, bytes, 4);
    return em && magic == MH_MAGIC_64 && pretend(cx, "bytes");
}

/* ---- Checking ---- */

static const char *folder, *object, *report;

static void expect(bool ok, const char *what, const char *detail) {
    if (!check_that(ok, __FILE__, __LINE__, what)) printf("FAIL %s: %s\n     ran: %.300s\n", what, detail ? detail : "", ran);
}

static bool exists(const char *path) {
    struct stat s;
    return !stat(path, &s) && s.st_size > 0;
}

/* Files of the folder other than the report. */
static uint32_t left_behind(void) {
    uint32_t count = 0;
    DIR *d = opendir(folder);
    for (struct dirent *e; d && (e = readdir(d)) != NULL;)
        if (e->d_name[0] != '.' && strcmp(e->d_name, "report")) count++;
    if (d) closedir(d);
    return count;
}

static const OneInput good[] = {
    {"a.swift", "func a() {}\n", 12}, {"b.swift", "func b() {}\nfunc c() {}\n", 24}, {"c.swift", "let d = 1\n", 10},
};
static const char *const everything[] = {"all"};
static OneOptions options = {
    .module_name = "M", .target = "arm64-apple-ios26.0-simulator", .platform = 7, .min_os = 26u << 16,
    .sdk_version = 26u << 16, .language_mode = 6, .open_caps = everything, .open_cap_count = 1,
};

typedef struct Outcome { PipeResult result; char why[512]; } Outcome;

static Outcome compile(const OneOptions *o, const OneInput *files, uint32_t count, uint32_t file, const char *to) {
    Outcome out = {PIPE_REFUSED, ""};
    const char *why = NULL;
    unlink(object);
    OneModule *m = pipe_open(o, files, count, &why);
    if (!m) snprintf(out.why, sizeof(out.why), "not opened: %s", why ? why : "");
    else out.result = pipe_emit_file(m, file, object, out.why, sizeof(out.why));
    if (m && to) expect(pipe_report_to(m, to), "report", "could not be written");
    pipe_close(m);
    return out;
}

static void expect_refused(const char *what, Outcome out, const char *reason) {
    expect(out.result == PIPE_REFUSED && strstr(out.why, reason), what, out.why);
    expect(!left_behind(), what, "left a file behind");
}

static void test_module_reuse(void) {
    Arena arena;
    arena_init(&arena, 65536);
    OneCx cx = {.arena = &arena};
    const char *names[] = {"first", "second"};
    for (uint32_t i = 0; i < 2; i++) {
        IrModule *m = ir_module_new(&cx);
        IrFunc *f = add_func(m, names[i], false);
        expect(ir_find_func(m, names[i]) == f, "reused module storage", names[i]);
        arena_reset(&arena);
    }
    arena_free(&arena);
}

static void test_good(void) {
    reset();
    plan.thunks = 5;
    plan.records = true;
    Outcome out = compile(&options, good, 3, 0, NULL);
    expect(out.result == PIPE_WRITTEN && exists(object) && left_behind() == 1, "good file", out.why);
    expect(emitted == 8 && initialized == 8 && verified == 24, "good file", "each function once");
    static const char start[] = "branches forms branches forms branches forms images headers names names names expand expanded expand "
        "expanded expand expanded members members members infer index check build tree scan declared attributes bodies lower raw init canonical regions canonical "
        "raw init canonical regions canonical raw init canonical regions canonical module protocols categories function function function thunk raw init canonical regions canonical function box ";
    expect(!strncmp(ran, start, sizeof(start) - 1), "good file", "order of the stages");
    size_t length = strlen(ran);
    static const char end[] = "function box finish gate bytes ";
    expect(length > sizeof(end) && !strcmp(ran + length - sizeof(end) + 1, end), "good file", "end of the stages");
}

/* The image can be the only requested output. Its files must pass the check that reads back the final bytes. */
static void test_image_checks(void) {
    for (int survey = 0; survey < 2; survey++) {
        reset();
        unlink(object);
        OneModuleOutput image = {.survey = survey};
        OneOptions o = options;
        o.module_image_out = &image;
        const char *why = NULL;
        OneModule *m = pipe_open(&o, good, 3, &why);
        expect(m && strstr(ran, "image "), "prepared declarations", why);
        plan.fault = WITH_REASON;
        plan.failing = "bytes";
        Outcome out = {0};
        out.result = pipe_emit_file(m, 0, NULL, out.why, sizeof(out.why));
        expect_refused("discarded object was checked", out, "told to");
        if (survey) {
            plan.fault = NO_FAULT;
            out.result = pipe_emit_file(m, 1, object, out.why, sizeof(out.why));
            expect(out.result == PIPE_WRITTEN && !left_behind(), "survey discarded the object", out.why);
        }
        pipe_close(m);
    }
}

/* Whatever fails, and whether or not it says why: a reason, and no object. */
static void test_faults(void) {
    static const char *const stages[] = {
        "branches", "images", "headers", "names", "expand", "expanded", "members", "infer", "index", "check", "build",
        "tree", "scan", "declared", "attributes", "bodies", "lower", "raw", "init", "regions", "canonical", "module", "protocols", "categories", "function", "thunk", "box", "finish", "gate",
        "bytes",
    };
    for (size_t i = 0; i < sizeof(stages) / sizeof(*stages); i++) {
        for (int fault = WITH_REASON; fault <= WITHOUT_REASON; fault++) {
            for (int shadow = 0; shadow < 2; shadow++) {
                reset();
                plan.thunks = 2;
                plan.records = true;
                plan.failing = stages[i];
                plan.fault = (Fault)fault;
                OneOptions o = options;
                o.shadow = shadow;
                Outcome out = compile(&o, good, 3, 0, NULL);
                expect_refused(stages[i], out, fault == WITH_REASON ? "told to" : ", bug, ");
            }
        }
    }
}

static void test_other_file(void) {
    static const char *const stages[] = {"branches", "names", "expand", "members"};
    for (size_t i = 0; i < sizeof(stages) / sizeof(*stages); i++) {
        reset();
        plan.failing = stages[i];
        plan.fault = WITH_REASON;
        plan.file = 2;
        expect_refused(stages[i], compile(&options, good, 3, 0, NULL), "another file of the module is not complete");
        expect(!strstr(ran, "check"), stages[i], "went on to the checker");
    }
    reset();
    OneInput broken[] = {good[0], {"b.swift", "func (", 6}, {"c.swift", NULL, 0}};
    expect_refused("syntax error next door", compile(&options, broken, 3, 0, NULL), "another file");
    expect_refused("syntax error", compile(&options, broken, 3, 1, NULL), "syntax error");
    expect_refused("no text", compile(&options, broken, 3, 2, NULL), "could not be read");
    reset();
    const char *const flags[] = {"SomeFeature"};
    OneOptions o = options;
    o.unknown_flags = flags;
    o.unknown_flag_count = 1;
    Outcome out = compile(&o, good, 3, 0, NULL);
    expect_refused("unknown feature", out, "the feature 'SomeFeature' is not supported yet");
}

static void test_capabilities(void) {
    for (int c = 0; c < ONE_CAP_COUNT; c++) {
        const char *open[ONE_CAP_COUNT];
        uint32_t count = 0;
        for (int other = 0; other < ONE_CAP_COUNT; other++)
            if (other != c) open[count++] = one_cap_name((OneCap)other);
        OneOptions o = options;
        o.open_caps = open;
        o.open_cap_count = count;
        reset();
        plan.uses = c;
        plan.file = 1;
        char reason[128];
        snprintf(reason, sizeof(reason), "closed, %s: ", one_cap_name((OneCap)c));
        expect_refused("closed capability", compile(&o, good, 3, 1, NULL), reason);
        expect(!strstr(ran, "check"), "closed capability", "went on to the checker");
        reset();
        plan.uses = c;
        plan.file = 1;
        Outcome out = compile(&o, good, 3, 0, NULL);
        expect(out.result == PIPE_WRITTEN, "capability of another file", out.why);
        unlink(object);
        reset();
        plan.uses = c;
        out = compile(&options, good, 3, 0, NULL);
        expect(out.result == PIPE_WRITTEN, "open capability", out.why);
        unlink(object);
    }
}

/* -O is no part of a file: every file of the module is refused, or none. */
static void test_level(void) {
    static const OneLevel levels[] = {ONE_LEVEL_SPEED, ONE_LEVEL_SIZE};
    for (size_t i = 0; i < sizeof(levels) / sizeof(*levels); i++) {
        const char *open[ONE_CAP_COUNT];
        OneOptions o = options;
        o.optimize = levels[i];
        o.open_caps = open;
        o.open_cap_count = 0;
        for (int c = 0; c < ONE_CAP_COUNT; c++)
            if (c != ONE_CAP_OPTIMIZE) open[o.open_cap_count++] = one_cap_name((OneCap)c);
        for (uint32_t file = 0; file < 3; file++) {
            reset();
            expect_refused("level", compile(&o, good, 3, file, NULL), "closed, optimize: ");
            expect(!strstr(ran, "check"), "level", "went on to the checker");
        }
        o.open_caps = options.open_caps;
        o.open_cap_count = options.open_cap_count;
        reset();
        Outcome out = compile(&o, good, 3, 0, NULL);
        expect(out.result == PIPE_WRITTEN, "open level", out.why);
        unlink(object);
    }
}

static void test_shadow(void) {
    OneOptions o = options;
    o.shadow = true;
    reset();
    Outcome out = compile(&o, good, 3, 0, NULL);
    expect(out.result == PIPE_WRITTEN && !left_behind(), "shadow", out.why);
    expect(strstr(ran, "gate bytes") != NULL, "shadow", "both checks run");
    reset();
    plan.failing = "scan";
    plan.fault = WITH_REASON;
    out = compile(&o, good, 3, 0, NULL);
    expect(out.result == PIPE_REFUSED && strstr(ran, "lower") && strstr(ran, "function"), "shadow", "goes on");
    expect(!strstr(ran, "gate"), "shadow", "does not check an incomplete object");
    static const char *const later[] = {"lower", "raw", "init", "canonical", "module"};
    for (size_t i = 0; i < sizeof(later) / sizeof(*later); i++) {
        reset();
        plan.failing = "scan";
        plan.fault = WITH_REASON;
        plan.also = later[i];
        out = compile(&o, good, 3, 0, NULL);
        expect(out.result == PIPE_REFUSED && !strstr(out.why, "without a reason"), "shadow", out.why);
    }
}

/* A data race: the program is wrong, whichever stage finds it, and what values do is not asked when the types race already. */
static void test_race(void) {
    static const char *const stages[] = {"declared", "attributes", "bodies", "regions"};
    for (size_t i = 0; i < sizeof(stages) / sizeof(*stages); i++) {
        for (int shadow = 0; shadow < 2; shadow++) {
            reset();
            plan.race = stages[i];
            OneOptions o = options;
            o.shadow = shadow;
            const Outcome out = compile(&o, good, 3, 0, NULL);
            expect(out.result == PIPE_WRONG && strstr(out.why, "a race") && !left_behind(), "race", out.why);
            expect(i == 3 || !strstr(ran, "regions"), "race", "the values were asked too");
        }
    }
}

/* A module that was not opened to its end has no declarations to ask about, whoever wants to hear all reasons. */
static void test_only(void) {
    static const char *const stages[] = {"headers", "images"};
    OneInput broken[] = {good[0], {"b.swift", "func (", 6}, good[2]};
    for (size_t i = 0; i <= sizeof(stages) / sizeof(*stages); i++) {
        reset();
        bool syntax = i == sizeof(stages) / sizeof(*stages);
        if (!syntax) plan.failing = stages[i];
        plan.fault = syntax ? NO_FAULT : WITH_REASON;
        const char *why = NULL;
        OneModule *m = pipe_open(&options, syntax ? broken : good, 3, &why);
        pipe_module(m)->keep_going = true;
        Outcome out = {PIPE_WRITTEN, ""};
        out.result = pipe_emit_file(m, 0, object, out.why, sizeof(out.why));
        expect_refused("all reasons", out, syntax ? "another file" : "told to");
        expect(!strstr(ran, "check"), "all reasons", "asked about a module that was not opened");
        pipe_close(m);
    }
}

static void test_lost_statement(void) {
    static const OneInput statement[] = {{"a.swift", "func f() {}\nf()\n", 16}, {"b.swift", "func g() {}\n", 12}};
    reset();
    expect_refused("statement in a library file", compile(&options, statement, 2, 0, NULL), "tree, source, base at 2:1: ");
    reset();
    Outcome other = compile(&options, statement, 2, 1, NULL);
    expect(other.result == PIPE_WRITTEN, "statement in another file", other.why);
    unlink(object);
}

static void test_used_everywhere(void) {
    const char *const open[] = {"base"};
    OneOptions o = options;
    o.open_caps = open;
    for (uint32_t file = 0; file < 3; file++) {
        reset();
        plan.uses_in_all = ONE_CAP_OPAQUE;
        expect_refused("used by the module", compile(&o, good, 3, file, NULL), "closed, opaque: ");
    }
}

/* What writes a closure or a box adds small functions while emission runs. */
static void test_forwarders(void) {
    reset();
    plan.thunks = 4;
    plan.records = plan.forwarders = true;
    Outcome out = compile(&options, good, 3, 0, NULL);
    expect(out.result == PIPE_WRITTEN && exists(object), "added functions", out.why);
    expect(emitted == 3 + 4 + 4 && initialized == emitted, "added functions", "each once");
    unlink(object);
}

static void test_sizes(void) {
    reset();
    static const OneInput empty[] = {{"a.swift", "", 0}, {"b.swift", "\n", 1}};
    for (uint32_t file = 0; file < 2; file++) {
        Outcome out = compile(&options, empty, 2, file, NULL);
        expect(out.result == PIPE_WRITTEN, "empty file", out.why);
        unlink(object);
    }
    const char *why = NULL;
    OneModule *none = pipe_open(&options, NULL, 0, &why);
    char text[64];
    expect(none && pipe_emit_file(none, 0, object, text, sizeof(text)) == PIPE_REFUSED, "module without files", text);
    pipe_close(none);
    expect(pipe_emit_file(NULL, 0, object, NULL, 0) == PIPE_REFUSED, "no module", "");
    reset();
    plan.functions = 20000;
    plan.thunks = 20000;
    plan.records = true;
    silent = true;
    Outcome out = compile(&options, good, 3, 0, NULL);
    silent = false;
    expect(out.result == PIPE_WRITTEN && emitted == 40000, "many functions", out.why);
    unlink(object);
}

/* A reason never runs over its buffer and says how many are left out. */
static void test_reasons(void) {
    OneCx *cx = one_test_cx("M");
    for (int i = 0; i < 300; i++) one_refuse(cx, ONE_CHECK, ONE_WHY_UNKNOWN, ONE_CAP_BASE, one_no_loc(), "reason %d", i);
    for (size_t size = 0; size < 400; size++) {
        char *why = malloc(size + 1);
        if (!why) abort();
        memset(why, 'x', size + 1);
        pipe_reasons(&cx->refusals, why, size);
        expect(why[size] == 'x', "reasons", "too long");
        if (size) expect(strlen(why) < size, "reasons", "no end");
        if (size > 100) expect(strstr(why, "reason 0") && strstr(why, " more"), "reasons", why);
        free(why);
    }
    one_test_cx_free(cx);
}

static void test_late_body(void) {
    reset();
    plan.late_body = true;
    expect_refused("late body", compile(&options, good, 3, 0, NULL), "a function got its body too late");
}

/* Without it the first function would be lost without a word. */
static void test_same_symbol(void) {
    reset();
    plan.same_symbol = true;
    expect_refused("same symbol", compile(&options, good, 3, 0, NULL), "two parts of the object have the same name: _");
}

static void test_stuck_request(void) {
    reset();
    plan.thunks = 1;
    plan.stuck = true;
    expect_refused("stuck request", compile(&options, good, 3, 0, NULL), "a request was neither made nor refused");
}

/* A folder that is missing is made, as the stock compiler does; a place that cannot be one is an error with its reason. */
static void test_no_folder(void) {
    reset();
    const char *kept = object;
    char path[1024], made[1024];
    snprintf(made, sizeof(made), "%s/none", folder);
    snprintf(path, sizeof(path), "%s/none/a.o", folder);
    object = path;
    Outcome out = compile(&options, good, 3, 0, NULL);
    expect(out.result == PIPE_WRITTEN && exists(path), "missing folder", out.why);
    unlink(path);
    expect(!rmdir(made), "missing folder", "something else is in it");
    FILE *f = fopen(made, "w");
    if (f) fclose(f);
    reset();
    out = compile(&options, good, 3, 0, NULL);
    expect(out.result == PIPE_IO_ERROR && strstr(out.why, "Not a directory"), "a file in place of the folder", out.why);
    unlink(made);
    object = kept;
}

static void test_report(void) {
    unlink(report);
    reset();
    OneOptions o = options;
    o.shadow = true;
    plan.uses = ONE_CAP_WRAPPERS;
    (void)compile(&o, good, 3, 0, report);
    reset();
    plan.failing = "lower";
    plan.fault = WITH_REASON;
    (void)compile(&o, good, 3, 0, report);
    FILE *f = fopen(report, "r");
    char line[2048];
    uint32_t lines = 0, bad = 0, modules = 0, files = 0, named = 0;
    bool wrappers = false, refusal = false;
    while (f && fgets(line, sizeof(line), f)) {
        uint32_t tabs = 0;
        for (const char *c = line; *c; c++) tabs += *c == '\t';
        lines++;
        bad += tabs != 7;
        modules += !strncmp(line, "-\tmodule\t3\t-\t4\t", 15);
        files += !strncmp(line, "0\tfile\t", 7);
        named += strstr(line, "swift") != NULL;
        wrappers |= !strncmp(line, "0\tfile\twritten\twrappers\t1\t", 25);
        refusal |= !strncmp(line, "0\tcheck\tunsupported\tbase\t0\t0\ttest_pipe.c:", 41);
    }
    if (f) fclose(f);
    snprintf(line, sizeof(line), "%u lines, %u bad, %u modules, %u files, %u with a name", lines, bad, modules, files, named);
    expect(modules == 2 && files == 2 && !bad && !named && wrappers && refusal, "report", line);
}

int main(void) {
    char place[] = "/tmp/test_pipe.XXXXXX";
    char paths[2][1024];
    folder = mkdtemp(place);
    if (!folder) return 1;
    snprintf(paths[0], sizeof(paths[0]), "%s/a.o", folder);
    snprintf(paths[1], sizeof(paths[1]), "%s/report", folder);
    object = paths[0];
    report = paths[1];
    setenv("TMPDIR", folder, 1);
    test_module_reuse();
    test_good();
    test_image_checks();
    test_faults();
    test_other_file();
    test_capabilities();
    test_level();
    test_shadow();
    test_race();
    test_only();
    test_lost_statement();
    test_used_everywhere();
    test_forwarders();
    test_sizes();
    test_reasons();
    test_late_body();
    test_same_symbol();
    test_stuck_request();
    test_no_folder();
    test_report();
    unlink(object);
    unlink(report);
    rmdir(folder);
    return check_done("pipeline");
}
