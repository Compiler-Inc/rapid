/*
 * em_debug.c: the line table and the functions of a debug build.
 *
 * The code never depends on it: with and without -g it has the same bytes. What nobody wrote gets line 0, as the stock
 * compiler does it, never the line of a neighbour; and nothing here refuses a file because a place is not known.
 * Everything in the text section has an entry: a function of the IR with its rows, any other range by its symbol alone.
 */
#include "dbg.h"

#include <string.h>

typedef struct Place {
    uint32_t pc, line, col;            /* line 0: nobody wrote what begins here */
} Place;

typedef struct FunctionLines {
    const IrFunc *func;
    uint32_t piece;                    /* of an async function */
    bool waits;                        /* the last place stands for operations that take that of the next one */
    ONE_VEC(Place) places;             /* behind the prologue, in the order of the code */
} FunctionLines;

struct EmDebug {
    ONE_VEC(const char *) files;
    uint32_t *file_ids;                /* one-based indices, zero means not yet used */
    uint32_t made_by_compiler;         /* the file of what is in no file, one-based */
    ONE_VEC(FunctionLines) functions;
    bool finished;
};

static bool wrong(OneCx *cx, SrcLoc loc, const char *text) {
    return one_refuse(cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, loc, "%s", text);
}

/* ---- Files ---- */

static bool source_file(EmModule *em, uint32_t index, uint32_t *id) {
    OneCx *cx = em->cx;
    struct EmDebug *d = em->debug;
    if (index >= cx->module->file_count || !cx->module->files[index].path || !*cx->module->files[index].path)
        return one_refuse(cx, ONE_EMIT, ONE_WHY_UNKNOWN, ONE_CAP_BASE, one_no_loc(), "no source path for debug lines");
    if (!d->file_ids[index]) {
        *ONE_PUSH(cx->arena, &d->files) = one_path_written(cx->arena, &cx->options->paths, ONE_PATH_DEBUG,
                                                           cx->module->files[index].path);
        d->file_ids[index] = d->files.count;
    }
    *id = d->file_ids[index] - 1;
    return true;
}

static uint32_t no_file(EmModule *em) {
    struct EmDebug *d = em->debug;
    if (!d->made_by_compiler) {
        *ONE_PUSH(em->cx->arena, &d->files) = "<compiler-generated>";
        d->made_by_compiler = d->files.count;
    }
    return d->made_by_compiler - 1;
}

bool em_debug_begin(EmModule *em) {
    OneCx *cx = em->cx;
    if (em->debug || !cx->module || !cx->module->files || cx->file >= cx->module->file_count)
        return wrong(cx, one_no_loc(), "invalid debug unit initialization");
    em->debug = ONE_NEW(cx->arena, struct EmDebug);
    em->debug->file_ids = ONE_NEW_N(cx->arena, uint32_t, cx->module->file_count);
    uint32_t primary;
    return source_file(em, cx->file, &primary);
}

/* ---- Rows ---- */

/* Whether the places in it are those of a file of this module. The stock compiler gives none to the functions for the
 * initial values of stored properties. */
static bool has_text(const IrFunc *f) {
    return f->file != ONE_NO_FILE && !f->is_thunk && f->entry != TL_ENTRY_STORED_INIT;
}

/* What takes the parameters, and all of a function that nobody wrote, has the place of the function itself. */
static bool was_written(const EmFn *e, SrcLoc loc) {
    const IrFunc *f = e->f;
    const IrInst *i = e->state ? e->state->inst : NULL;
    if (!loc.line || !has_text(f) || (i && (i->at.flags & IR_F_IMPLICIT))) return false;
    if (i && i->op == IR_HOP_TO_EXECUTOR_OP && f->sig->async) return true;      /* before the first statement */
    return f->entry == TL_ENTRY_GLOBAL_INIT || f->entry == TL_ENTRY_DEFAULT_ARG || f->entry == TL_ENTRY_ADDRESSOR || loc.line != f->loc.line || loc.col != f->loc.col;
}

/* Operations that only get something ready for the next one, so that nobody stops at them on the way to it. */
static bool prepares(const IrInst *i) {
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP: case IR_FLOAT_LITERAL_OP: case IR_STRING_LITERAL_OP: case IR_FUNCTION_REF_OP:
    case IR_METATYPE_OP: case IR_STRUCT_OP: case IR_STRUCT_EXTRACT_OP: case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_DESTRUCTURE_STRUCT_OP: case IR_TUPLE_OP: case IR_TUPLE_EXTRACT_OP: case IR_TUPLE_ELEMENT_ADDR_OP:
    case IR_DESTRUCTURE_TUPLE_OP: case IR_PROJECT_BOX_OP: case IR_BEGIN_BORROW_OP: case IR_END_BORROW_OP:
    case IR_ALLOC_STACK_OP: case IR_DEALLOC_STACK_OP: case IR_DEBUG_VALUE_OP: case IR_UNDEF_OP:
        return true;
    case IR_BEGIN_ACCESS_OP: return !(i->at.flags & IR_F_DYNAMIC);
    case IR_LOAD_OP: return (i->at.flags & IR_F_COPY) == 0;
    case IR_END_ACCESS_OP: return !i->operands[0]->def || !(i->operands[0]->def->at.flags & IR_F_DYNAMIC);
    default: return false;
    }
}

void em_debug_loc(EmFn *e, SrcLoc loc) {
    struct EmDebug *d = e->em->debug;
    if (!d) return;
    if (d->finished) {
        wrong(e->cx, loc, "debug location after the line table was finished");
        return;
    }
    FunctionLines *f = d->functions.count ? &d->functions.items[d->functions.count - 1] : NULL;
    const uint32_t piece = em_async_piece(e);
    if (!f || f->func != e->f || f->piece != piece) {
        f = ONE_PUSH(e->cx->arena, &d->functions);
        *f = (FunctionLines){.func = e->f, .piece = piece};
    }
    Place p = {.pc = em_pc(e)};
    if (was_written(e, loc)) p.line = loc.line, p.col = loc.col;
    const bool waits = e->state && e->state->inst && prepares(e->state->inst);
    if (f->waits) {
        Place *last = &f->places.items[f->places.count - 1];
        *last = (Place){.pc = last->pc, .line = p.line, .col = p.col};
        f->waits = waits;
        return;
    }
    f->waits = waits;
    /* Markers come before the code. If the last operation wrote no bytes, the address belongs to the next one alone. */
    if (f->places.count && f->places.items[f->places.count - 1].pc == p.pc) f->places.count--;
    *ONE_PUSH(e->cx->arena, &f->places) = p;
}

/* A line begins where a row has another one than the last row that had any: code that nobody wrote does not end it. The
 * prologue has the line of the declaration, that of a later piece of an async function the line that it goes on in. */
static void write_rows(OneCx *cx, const EmRange *range, const FunctionLines *f, DebugFunction *out) {
    uint32_t n = f ? f->places.count : 0;
    DebugLine *rows = ONE_NEW_N(cx->arena, DebugLine, n + 1);
    DebugLine entry = {.offset = range->start, .file = out->file, .line = out->artificial ? 0 : out->line};
    if (range->resume) {
        uint32_t i = 0;
        while (i < n && !f->places.items[i].line) i++;
        entry.line = i < n ? f->places.items[i].line : 0;
    }
    uint32_t line = entry.line;
    bool body = false;
    const Dcl *d = f ? f->func->decl : NULL;
    const bool implied = d && !range->resume && has_text(f->func) && out->line && !out->artificial &&
                         (d->flags & DCL_F_IMPLICIT) && (d->kind == DCL_INIT || d->kind == DCL_DEINIT);
    out->lines = rows;
    out->line_count = 0;
    rows[out->line_count++] = entry;
    for (uint32_t i = 0; i < n; i++) {
        const Place *p = &f->places.items[i];
        const DebugLine *last = &rows[out->line_count - 1];
        if (p->pc >= range->end || (last->line == p->line && (!p->line || (body && last->column == p->col)))) continue;
        DebugLine row = {.offset = p->pc, .file = out->file, .line = p->line, .column = p->col};
        if (!p->line || p->line == line) row.flags = DEBUG_LINE_CONTINUES;
        if (p->line) {
            if (!body) row.flags = DEBUG_LINE_BODY;
            body = true;
            line = p->line;
        }
        /* An init that nobody wrote: the debugger stops at its type. */
        if (!p->line && !body && implied) {
            row = (DebugLine){.offset = p->pc, .file = out->file, .line = out->line, .flags = DEBUG_LINE_BODY};
            body = true;
        }
        if (p->pc == range->start) out->line_count = 0;
        rows[out->line_count++] = row;
    }
}

/* ---- Functions ---- */

static const char *accessor_name(DclAcc acc) {
    switch (acc) {
    case DCL_GET: return "get";
    case DCL_SET: return "set";
    case DCL_MODIFY: return "modify";
    case DCL_READ: return "read";
    case DCL_WILL_SET: return "willset";
    case DCL_DID_SET: return "didset";
    case DCL_INIT_ACC: return "init";
    case DCL_ADDRESS: case DCL_MUT_ADDRESS: return "addressor";
    case DCL_BORROW: return "borrow";
    case DCL_MUTATE: return "mutate";
    case DCL_ACC_COUNT: break;
    }
    return NULL;
}

/* What it is called in the source. NULL: nothing there has a name for it, only its symbol does. */
static const char *name_of(OneCx *cx, const IrFunc *f) {
    const Dcl *d = f->decl;
    if (!d || f->is_thunk) return NULL;
    switch ((TlEntry)f->entry) {
    case TL_ENTRY_SELF: case TL_ENTRY_ALLOC: case TL_ENTRY_INIT: case TL_ENTRY_DEALLOC: case TL_ENTRY_DESTROY:
    case TL_ENTRY_ISOLATED_DEALLOC:
        break;
    case TL_ENTRY_ADDRESSOR:
        return d->name.len ? one_printf(cx->arena, "%.*s", (int)d->name.len, d->name.ptr) : NULL;
    default: return NULL;
    }
    if (d->kind == DCL_ACCESSOR && d->parent) {
        const char *which = accessor_name(d->acc);
        const StrView storage = d->parent->name;
        return which && storage.len ? one_printf(cx->arena, "%.*s.%s", (int)storage.len, storage.ptr, which) : NULL;
    }
    if ((d->kind != DCL_FUNC && d->kind != DCL_INIT && d->kind != DCL_DEINIT) || !d->name.len) return NULL;
    return one_printf(cx->arena, "%.*s", (int)d->name.len, d->name.ptr);
}

static bool is_helper(const IrFunc *f) {
    return f->is_thunk || f->entry == TL_ENTRY_DEFAULT_ARG || f->entry == TL_ENTRY_STORED_INIT || f->entry == TL_ENTRY_GLOBAL_INIT;
}

/* An accessor that nobody wrote and an initial value are declared nowhere, but an init or deinit is where its type is. */
static uint32_t declared_at(const IrFunc *f) {
    if (!has_text(f) || f->entry == TL_ENTRY_STORED_INIT) return 0;
    if (f->decl && f->decl->kind == DCL_ACCESSOR && !f->decl->acc_ast) return 0;
    if (f->loc.line) return f->loc.line;
    return f->decl ? f->decl->loc.line : 0;
}

/* `f` NULL: no function of the IR, like the metadata accessor of a type. The debugger's names have no underscore of the
 * object format in front. */
static bool describe(EmModule *em, const EmRange *range, const FunctionLines *f, DebugFunction *out) {
    OneCx *cx = em->cx;
    int at = me_find_sym(em->me, range->symbol);
    const char *symbol = at >= 0 && range->symbol[0] == '_' ? range->symbol + 1 : range->symbol;
    if (at < 0) at = me_find_sym(em->me, one_printf(cx->scratch, "_%s", symbol));
    const IrFunc *ir = f ? f->func : NULL;
    if (ir && (!ir->symbol || (range->resume ? strncmp(symbol, ir->symbol, strlen(ir->symbol)) : strcmp(symbol, ir->symbol))))
        return wrong(cx, ir->loc, "line table does not match its function range");
    *out = (DebugFunction){
        .name = ir ? name_of(cx, ir) : NULL, .linkage_name = symbol, .offset = range->start,
        .size = range->end - range->start, .line = ir ? declared_at(ir) : 0, .artificial = !ir || is_helper(ir),
        .external = range->resume ? ir && ir->linkage != IR_PRIVATE : at >= 0 && em->me->syms[at].is_ext
    };
    if (!ir || !has_text(ir)) out->file = no_file(em);
    else if (!source_file(em, ir->file, &out->file)) return false;
    write_rows(cx, range, f, out);
    return true;
}

static bool name_sections(EmModule *em, int first) {
    for (int i = first; i < em->me->nsecs; ++i) {
        const MeSec *s = &em->me->secs[i];
        if (!s->len) continue;
        if (s->len > UINT32_MAX)
            return one_refuse(em->cx, ONE_EMIT, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, one_no_loc(),
                              "debug section exceeds the object offset range");
        const char *name = one_printf(em->cx->scratch, "%.16s", s->sectname);
        if (!em_range(em, (EmRange){.kind = EM_RANGE_DATA, .section = i, .end = (uint32_t)s->len, .symbol = name})) return false;
    }
    return true;
}

bool em_debug_finish(EmModule *em) {
    struct EmDebug *d = em->debug;
    OneCx *cx = em->cx;
    if (!d || em->body_open) return wrong(cx, one_no_loc(), "invalid debug unit finalization");
    if (d->finished) return true;
    if (one_mark(cx)) return false;
    if (!me_ok(em->me)) return wrong(cx, one_no_loc(), "cannot attach debug lines to an invalid object");
    const int text = em->cg->secs.text;
    DebugFunction *funcs = ONE_NEW_N(cx->arena, DebugFunction, em->ranges.count + 1);
    uint32_t count = 0, next = 0;
    for (uint32_t i = 0; i < em->ranges.count; ++i) {
        const EmRange *r = &em->ranges.items[i];
        if (r->kind != EM_RANGE_CODE || r->section != text) continue;
        const FunctionLines *f = next < d->functions.count ? &d->functions.items[next] : NULL;
        if (f && f->places.items[0].pc >= r->end) f = NULL;
        if (f && f->places.items[0].pc < r->start) break;
        /* Linker-private stubs (e.g. l_ma_*, l_ow_*) are omitted from ld64's symbol table
         * and debug map; skip them so object DWARF has no unmappable relocations. */
        if (!f && r->symbol && r->symbol[0] == 'l' && r->symbol[1] == '_') continue;
        if (!describe(em, r, f, &funcs[count])) return false;
        if (em->dbg) dbg_function(em, r, f ? f->func : NULL, &funcs[count]);
        count++;
        next += f != NULL;
    }
    if (next != d->functions.count) return wrong(cx, one_no_loc(), "debug lines without a matching code range");
    const char *directory = one_compilation_dir(cx->arena, &cx->options->paths);
    if (!directory)
        return one_refuse(cx, ONE_EMIT, ONE_WHY_UNKNOWN, ONE_CAP_BASE, one_no_loc(),
                          "the folder of the compilation cannot be found out");
    DebugUnit unit = {
        .directory = directory, .files = d->files.items, .file_count = d->files.count,
        .functions = funcs, .function_count = count, .root = em->dbg ? dbg_unit(em) : NULL
    };
    const int first = em->me->nsecs;
    if (!debug_info_emit(em->me, text, &unit))
        return one_refuse(cx, ONE_EMIT, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, one_no_loc(),
                          "cannot encode debug unit for the emitted text");
    if (!name_sections(em, first)) return false;
    d->finished = true;
    return true;
}
