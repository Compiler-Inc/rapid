#include "async_frame.h"

/*
 * Native frame of every funclet, from high to low addresses:
 *   x29 + 8    x30 of whoever resumed us
 *   x29        x29 of whoever resumed us, bit 60 set: an async frame record
 *   x29 - 8    the function's own async context (x22)
 *   x29 - 16   saved x21, which async code must hand back unchanged
 *   x29 - 80   x19, x23-x28 and a free word, if AfOptions.saved_registers is set
 *   sp         AfOptions.stack_bytes of scratch
 * Leaving a funclet always removes this frame before the tail branch. Stack
 * arguments passed to us are ours to pop. The entry copies them to the context
 * and pops them at once, so all funclets start from the same stack pointer.
 */

typedef struct {
    char *entry;        /* symbol of the entry used by other funclets, or NULL */
    size_t at;
    unsigned funclet;   /* 0 until placed */
    bool own_entry;     /* the block starts a funclet, so entry is the block */
} AfBlockInfo;

typedef struct {
    size_t at;
    AfBlock block;
} AfFixup;

typedef struct {
    char *symbol;
    bool used, placed;
} AfPoint;

typedef struct {
    AfMem from;
    uint32_t offset, size;
} AfStackArg;

struct AfFunc {
    AfModule *mod;
    char *symbol;
    AfOptions options;
    uint32_t context_bytes;
    uint32_t incoming;          /* context offset of the copied stack arguments */
    unsigned funclet;           /* number of the current funclet, from 1 */
    unsigned next_name;
    bool ended;                 /* the current path has been left */
    bool has_call_slots, reload_self;
    AfMem child, entry, self, closure;
    AfCall *call;
    AfCallee callee;
    char *resume;               /* return funclet of the open call */
    AfBlockInfo *blocks;
    AfFixup *fixups;            /* unresolved branches of the current funclet */
    AfPoint *points;
    AfStackArg *stack;
    size_t nblocks, nfixups, npoints, nstack;
    size_t cap_blocks, cap_fixups, cap_points, cap_stack;
    size_t oldest;              /* no unresolved conditional branch is before this */
};

enum {
    AF_FRAME = 32,
    AF_REACH = 1 << 19,         /* rescue conditional branches at half their reach */
    AF_PAGE = 1 << 14,
    AF_MAX_SCRATCH = 1 << 18    /* pool threads have small stacks */
};

/* ---- Moves ---- */

static bool af_register(MeBuilder *m, int reg, bool zero) {
    if (reg >= 0 && reg <= 30 && reg != 18) return true;
    return (zero && reg == 31) || me_fail(m, "async frame: invalid register");
}

static void af_mov(MeBuilder *m, int t, int dst, int src) {
    if (dst != src) me_emit_u32(m, t, me_mov_x(dst, src));
}

/* reg = base + off. temp may equal reg unless reg is also the base. */
static void af_lea(MeBuilder *m, int t, int reg, int base, uint32_t off, int temp) {
    if (off < 4096) {
        if (off || reg != base) me_emit_u32(m, t, me_add_imm(reg, base, off));
    } else if (off < (1u << 24)) {
        me_emit_u32(m, t, me_add_imm(reg, base, off >> 12) | (1u << 22));
        if (off & 4095) me_emit_u32(m, t, me_add_imm(reg, reg, off & 4095));
    } else {
        if (temp == base) { me_fail(m, "async frame: no register for a large offset"); return; }
        me_emit_mov_imm64(m, t, temp, off);
        /* add reg, base, temp, uxtx: the only register form that accepts sp */
        me_emit_u32(m, t, 0x8B206000u | (uint32_t)temp << 16 | (uint32_t)base << 5 | (uint32_t)reg);
    }
}

/* One load or store of 1 << shift bytes. temp holds the address when the offset
 * does not fit, so it must not be the stored register. */
static void af_move(MeBuilder *m, int t, bool load, bool fp, int reg, AfMem mem,
                    unsigned shift, int temp) {
    uint32_t size = 1u << shift;
    /* Unsigned scaled form. A 16-byte access uses size 0 and opc bit 23. */
    uint32_t op = 0x39000000u | (fp ? 1u << 26 : 0) | (load ? 1u << 22 : 0) |
                  (shift == 4 ? 1u << 23 : shift << 30);
    int base = mem.base;
    uint32_t off = mem.off;
    if (off % size || off / size > 4095) {
        if (off < 256) {
            op &= ~(1u << 24);          /* unscaled, signed 9-bit offset */
            me_emit_u32(m, t, op | off << 12 | (uint32_t)base << 5 | (uint32_t)reg);
            return;
        }
        if (!load && !fp && reg == temp) {
            me_fail(m, "async frame: x16 cannot be stored at a large offset");
            return;
        }
        if (off < (1u << 24) && !((off & 4095) % size)) {
            me_emit_u32(m, t, me_add_imm(temp, base, off >> 12) | (1u << 22));
            off &= 4095;
        } else {
            if (base == temp && off >= (1u << 24)) {
                me_fail(m, "async frame: no register for a large offset");
                return;
            }
            af_lea(m, t, temp, base, off, temp);
            off = 0;
        }
        base = temp;
    }
    me_emit_u32(m, t, op | (off / size) << 10 | (uint32_t)base << 5 | (uint32_t)reg);
}

static bool af_shift(MeBuilder *m, uint32_t size, unsigned low, unsigned high, unsigned *shift) {
    for (unsigned i = low; i <= high; ++i)
        if (size == 1u << i) { *shift = i; return true; }
    return me_fail(m, "async frame: unsupported move size");
}

static bool af_base(MeBuilder *m, AfMem mem) {
    return (mem.base <= 31 && mem.base != 18) || me_fail(m, "async frame: invalid base register");
}

void af_load(MeBuilder *m, int text, int reg, AfMem from, uint32_t size) {
    unsigned shift;
    if (af_register(m, reg, false) && af_base(m, from) && af_shift(m, size, 0, 3, &shift))
        af_move(m, text, true, false, reg, from, shift, 16);
}

void af_store(MeBuilder *m, int text, int reg, AfMem to, uint32_t size) {
    unsigned shift;
    if (af_register(m, reg, true) && af_base(m, to) && af_shift(m, size, 0, 3, &shift))
        af_move(m, text, false, false, reg, to, shift, 16);
}

static bool af_fp_register(MeBuilder *m, int reg) {
    return (reg >= 0 && reg <= 31) || me_fail(m, "async frame: invalid register");
}

void af_load_fp(MeBuilder *m, int text, int reg, AfMem from, uint32_t size) {
    unsigned shift;
    if (af_fp_register(m, reg) && af_base(m, from) && af_shift(m, size, 1, 4, &shift))
        af_move(m, text, true, true, reg, from, shift, 16);
}

void af_store_fp(MeBuilder *m, int text, int reg, AfMem to, uint32_t size) {
    unsigned shift;
    if (af_fp_register(m, reg) && af_base(m, to) && af_shift(m, size, 1, 4, &shift))
        af_move(m, text, false, true, reg, to, shift, 16);
}

void af_address(MeBuilder *m, int text, int reg, AfMem mem) {
    if (af_register(m, reg, false) && af_base(m, mem))
        af_lea(m, text, reg, mem.base, mem.off, reg == mem.base ? 16 : reg);
}

/* A definition in this object is addressed directly, like swiftc does. One
 * that is still unknown may turn out to be external and needs the GOT. */
static void af_symbol(MeBuilder *m, int t, int reg, const char *symbol) {
    int index = me_find_sym(m, symbol);
    if (index >= 0 && m->syms[index].sec_idx >= 0) me_emit_adr_sym(m, t, reg, symbol);
    else cg_emit_got_load_x(m, t, reg, symbol);
}

/* The standard library's metadata of Void, Any, AnyObject and the builtin types starts
 * a word after its symbol, behind the pointer to the value witnesses. */
static bool af_full_metadata(const MeBuilder *m, const char *symbol) {
    if (strncmp(symbol, "_$sy", 4) && strncmp(symbol, "_$sB", 4)) return false;
    int index = me_find_sym(m, symbol);
    return symbol[strlen(symbol) - 1] == 'N' && (index < 0 || m->syms[index].sec_idx < 0);
}

void af_meta(MeBuilder *m, int text, int reg, AfMeta meta) {
    if (!af_register(m, reg, false)) return;
    if (meta.kind == AF_META_MEM) {
        af_load(m, text, reg, meta.mem, 8);
    } else if (!meta.symbol || !*meta.symbol) {
        me_fail(m, "async frame: metadata without a symbol");
    } else if (meta.kind == AF_META_SYMBOL) {
        af_symbol(m, text, reg, meta.symbol);
        if (af_full_metadata(m, meta.symbol)) me_emit_u32(m, text, me_add_imm(reg, reg, 8));
    } else if (meta.kind == AF_META_ACCESSOR) {
        me_emit_u32(m, text, me_movz_x(0, 0));
        me_emit_bl(m, text, meta.symbol);
        af_mov(m, text, reg, 0);
    } else {
        me_fail(m, "async frame: invalid metadata kind");
    }
}

/* ---- Module ---- */

void af_module_init(AfModule *m, CgModule *mod) {
    memset(m, 0, sizeof(*m));
    m->mod = mod;
    m->text = mod->secs.text;
}

static void af_record(AfModule *m, char ***table, int *count, size_t *cap, int index) {
    MeBuilder *b = &m->mod->me;
    if (index < 0 || !me_ok(b)) return;
    if (*count >= INT32_MAX / 4) { me_fail(b, "async frame: funclet table too large"); return; }
    char **grown = me_grow(*table, cap, (size_t)*count + 1, sizeof(*grown), 16);
    if (!grown) { me_fail(b, "async frame: cannot grow funclet table"); return; }
    *table = grown;
    grown[(*count)++] = b->syms[index].name;
}

/* Every pointer is relative to the start of its section, also when another
 * emitter has already written a part of the same table. */
static void af_table(AfModule *m, const char *section, const char *base, char **names, int count) {
    MeBuilder *b = &m->mod->me;
    if (!count || !me_ok(b)) return;
    int s = me_sec(b, "__TEXT", section, 2, S_COALESCED | S_ATTR_NO_DEAD_STRIP);
    if (s < 0) return;
    size_t off = b->secs[s].len;
    if ((off & 3) || off > INT32_MAX || (size_t)count > (INT32_MAX - off) / 4) {
        me_fail(b, "async frame: funclet table too large");
        return;
    }
    int index = me_find_sym(b, base);
    if (index < 0 || b->syms[index].sec_idx < 0) {
        me_def(b, base, s, 0, false, false, false);
    } else if (b->syms[index].sec_idx != s || b->syms[index].sec_off) {
        me_fail(b, "async frame: conflicting funclet table");
        return;
    }
    for (int i = 0; i < count && me_ok(b); ++i, off += 4)
        me_emit_rel32(b, s, names[i], base, -(int32_t)off);
}

void af_module_finish(AfModule *m) {
    if (m->open) { me_fail(&m->mod->me, "async frame: function still open"); return; }
    af_table(m, "__swift_as_entry", "___swift_async_entry_functlets", m->entries, m->nentries);
    af_table(m, "__swift_as_ret", "___swift_async_ret_functlets", m->returns, m->nreturns);
    af_table(m, "__swift_as_cont", "___swift_async_cont_functlets",
             m->continuations, m->ncontinuations);
    m->nentries = m->nreturns = m->ncontinuations = 0;
}

void af_module_free(AfModule *m) {
    free(m->entries);
    free(m->returns);
    free(m->continuations);
    memset(m, 0, sizeof(*m));
}

/* ---- Frames ---- */

MeBuilder *af_builder(AfFunc *f) { return f ? &f->mod->mod->me : NULL; }
int af_text(const AfFunc *f) { return f ? f->mod->text : -1; }

static void af_word(AfFunc *f, uint32_t word) { me_emit_u32(af_builder(f), f->mod->text, word); }

static size_t af_here(AfFunc *f) {
    MeSec *s = me_section(af_builder(f), f->mod->text);
    return s ? s->len : 0;
}

static void af_enter(AfFunc *f) {
    af_word(f, 0xB24403BDu);            /* orr x29, x29, #1<<60 */
    af_word(f, 0xA9BE5BF5u);            /* stp x21, x22, [sp, #-32]! */
    af_word(f, 0xA9017BFDu);            /* stp x29, x30, [sp, #16] */
    af_word(f, me_add_imm(29, 31, 16));
    if (f->options.saved_registers) {
        af_word(f, 0xA9BC5FF3u);        /* stp x19, x23, [sp, #-64]! */
        af_word(f, 0xA90167F8u);        /* stp x24, x25, [sp, #16] */
        af_word(f, 0xA9026FFAu);        /* stp x26, x27, [sp, #32] */
        af_word(f, 0xF9001BFCu);        /* str x28, [sp, #48] */
    }
    /* Touch every page on the way down, so that an overflow hits the guard. */
    uint32_t left = f->options.stack_bytes;
    for (; left >= AF_PAGE; left -= AF_PAGE) {
        af_word(f, me_sub_imm(31, 31, AF_PAGE >> 12) | (1u << 22));
        af_word(f, 0xF90003FFu);        /* str xzr, [sp] */
    }
    if (left >= 4096) af_word(f, me_sub_imm(31, 31, left >> 12) | (1u << 22));
    if (left & 4095) af_word(f, me_sub_imm(31, 31, left & 4095));
}

/* Only x21, x29, x30 and sp change. The arguments of the next function stay. */
static void af_leave(AfFunc *f) {
    if (f->options.saved_registers) {
        af_word(f, 0xA97B5FB3u);        /* ldp x19, x23, [x29, #-80] */
        af_word(f, 0xA97C67B8u);        /* ldp x24, x25, [x29, #-64] */
        af_word(f, 0xA97D6FBAu);        /* ldp x26, x27, [x29, #-48] */
        af_word(f, 0xF85E03BCu);        /* ldur x28, [x29, #-32] */
    }
    if (f->options.stack_bytes || f->options.saved_registers) af_word(f, me_sub_imm(31, 29, 16));
    af_word(f, 0xA9417BFDu);            /* ldp x29, x30, [sp, #16] */
    af_word(f, 0xF84207F5u);            /* ldr x21, [sp], #32 */
    af_word(f, 0x9243FBBDu);            /* and x29, x29, #~(1<<60) */
}

/* The test mode overwrites everything that the interface calls free, so that a
 * value kept across a suspension or a block boundary cannot go unnoticed. */
static void af_poison(AfFunc *f, unsigned gp, unsigned fp, bool keep_self, bool scratch) {
    if (!f->mod->poison) return;
    MeBuilder *m = af_builder(f);
    int t = f->mod->text;
    me_emit_mov_imm64(m, t, 17, 0xDEAD4BADDEAD4BADu);
    if (scratch && f->options.stack_bytes) {
        af_word(f, me_add_imm(16, 31, 0));
        me_emit_mov_imm64(m, t, 15, f->options.stack_bytes / 16);
        size_t loop = af_here(f);
        af_word(f, 0xA8814611u);        /* stp x17, x17, [x16], #16 */
        af_word(f, 0xF10005EFu);        /* subs x15, x15, #1 */
        me_patch_bcond(m, t, me_emit_bcond_ph(m, t, 1), loop);
    }
    for (unsigned i = gp; i < 17; ++i) af_word(f, me_mov_x((int)i, 17));
    if (!keep_self) af_word(f, me_mov_x(20, 17));
    af_word(f, me_mov_x(21, 17));
    for (unsigned i = fp; i < 32; ++i)
        if (i < 8 || i > 15) af_word(f, 0x9E670220u | i);   /* fmov di, x17 */
}

static char *af_copy(MeBuilder *m, const char *text) {
    size_t n = strlen(text) + 1;
    char *copy = malloc(n);
    if (copy) memcpy(copy, text, n);
    else me_fail(m, "async frame: out of memory");
    return copy;
}

/* Funclets are named like swiftc's, so that tools show the function and the
 * part. The builder owns the returned name. */
static char *af_name(AfFunc *f, const char *kind) {
    MeBuilder *m = af_builder(f);
    size_t cap = strlen(f->symbol) + strlen(kind) + 16;
    char *name = malloc(cap);
    if (!name) { me_fail(m, "async frame: out of memory"); return NULL; }
    do snprintf(name, cap, "%s%s%u_", f->symbol, kind, f->next_name++);
    while (me_find_sym(m, name) >= 0);
    int index = me_sym(m, name);
    free(name);
    return index < 0 ? NULL : m->syms[index].name;
}

bool af_free_symbol(MeBuilder *m, const char *symbol) {
    int index = me_find_sym(m, symbol);
    return index < 0 || m->syms[index].sec_idx < 0 || me_fail(m, "async frame: symbol already defined");
}

/* ---- Blocks ---- */

static void af_patch(AfFunc *f, size_t at, size_t to) {
    MeBuilder *m = af_builder(f);
    if (!me_ok(m)) return;
    int t = f->mod->text;
    uint32_t word;
    memcpy(&word, m->secs[t].data + at, 4);
    if (word >> 26 == 5) me_patch_b(m, t, at, to);
    else if (word >> 24 == 0x54) me_patch_bcond(m, t, at, to);
    else me_patch_cb(m, t, at, to);
}

static bool af_far(AfFunc *f, size_t at) {
    return af_builder(f)->secs[f->mod->text].data[at + 3] >> 2 == 5;    /* b */
}

static void af_fixup(AfFunc *f, size_t at, AfBlock block) {
    MeBuilder *m = af_builder(f);
    if (!me_ok(m)) return;
    if (!f->nfixups) f->oldest = at;
    AfFixup *grown = me_grow(f->fixups, &f->cap_fixups, f->nfixups + 1, sizeof(*grown), 16);
    if (!grown) { me_fail(m, "async frame: cannot grow branch table"); return; }
    f->fixups = grown;
    f->fixups[f->nfixups++] = (AfFixup){ at, block };
}

/* Point all pending branches to block at the current position. */
static void af_resolve(AfFunc *f, AfBlock block) {
    size_t kept = 0, here = af_here(f);
    for (size_t i = 0; i < f->nfixups; ++i) {
        if (f->fixups[i].block == block) af_patch(f, f->fixups[i].at, here);
        else f->fixups[kept++] = f->fixups[i];
    }
    f->nfixups = kept;
}

/* A conditional branch reaches 1 MB. Before one gets lost, give it a longer
 * branch nearby. Registers and flags are untouched. */
static void af_rescue(AfFunc *f) {
    size_t here = af_here(f), oldest = here;
    if (!f->nfixups || here - f->oldest <= AF_REACH) return;
    for (size_t i = 0; i < f->nfixups; ++i)
        if (f->fixups[i].at < oldest && !af_far(f, f->fixups[i].at)) oldest = f->fixups[i].at;
    f->oldest = oldest;
    if (here - oldest <= AF_REACH) return;
    MeBuilder *m = af_builder(f);
    int t = f->mod->text;
    size_t over = me_emit_b_ph(m, t), count = f->nfixups, kept = 0;
    for (size_t i = 0; i < count && me_ok(m); ++i) {
        AfFixup fix = f->fixups[i];
        if (!af_far(f, fix.at)) {
            /* Branches to the same block share an island. */
            size_t island = me_emit_b_ph(m, t), left = i + 1;
            if (!me_ok(m)) return;
            af_patch(f, fix.at, island);
            for (size_t j = left; j < count; ++j) {
                AfFixup other = f->fixups[j];
                if (other.block == fix.block && !af_far(f, other.at)) af_patch(f, other.at, island);
                else f->fixups[left++] = other;
            }
            count = left;
            fix.at = island;
        }
        f->fixups[kept++] = fix;
    }
    f->nfixups = kept;
    f->oldest = af_here(f);
    me_patch_b(m, t, over, af_here(f));
}

/* Common checks of every operation that emits code. */
static bool af_ready(AfFunc *f) {
    if (!f || !me_ok(af_builder(f))) return false;
    af_rescue(f);
    return me_ok(af_builder(f));
}

static bool af_closed(AfFunc *f) {
    return af_ready(f) && (!f->call || me_fail(af_builder(f), "async frame: a call is still open"));
}

static char *af_block_entry(AfFunc *f, AfBlock block) {
    if (!f->blocks[block].entry) f->blocks[block].entry = af_name(f, "TY");
    return f->blocks[block].entry;
}

static void af_leave_to(AfFunc *f, AfBlock block) {
    char *entry = af_block_entry(f, block);
    af_leave(f);
    if (entry) me_emit_b(af_builder(f), f->mod->text, entry);
}

/* The code of a funclet is complete. Branches to blocks that are not part of it
 * leave through a stub here, behind the final tail branch. */
static void af_close(AfFunc *f) {
    while (f->nfixups && me_ok(af_builder(f))) {
        AfBlock block = f->fixups[0].block;
        af_resolve(f, block);
        af_leave_to(f, block);
    }
}

enum { AF_ENTRY, AF_RETURN, AF_CONTINUE };

static void af_open(AfFunc *f, const char *symbol, int kind) {
    MeBuilder *m = af_builder(f);
    AfModule *mod = f->mod;
    af_close(f);
    if (!symbol || !me_ok(m)) return;
    cg_emit_align_text(mod->mod);
    if (kind != AF_ENTRY) {
        int index = me_def_here(m, symbol, mod->text, false, false, false);
        if (kind == AF_RETURN)
            af_record(mod, &mod->returns, &mod->nreturns, &mod->cap_returns, index);
        else
            af_record(mod, &mod->continuations, &mod->ncontinuations, &mod->cap_continuations, index);
    }
    f->funclet++;
    f->ended = false;
    af_enter(f);
    if (kind == AF_RETURN) {
        /* The callee hands back its own context. Its first word is ours. */
        af_word(f, me_ldr_x_imm(22, 22, 0));
        af_word(f, 0xF81F83B6u);        /* stur x22, [x29, #-8] */
    }
}

static bool af_block_ok(AfFunc *f, AfBlock block) {
    return (block >= 0 && (size_t)block < f->nblocks) ||
           me_fail(af_builder(f), "async frame: invalid block");
}

AfBlock af_block(AfFunc *f) {
    if (!f) return -1;
    AfBlockInfo *grown = f->nblocks < INT32_MAX ?
        me_grow(f->blocks, &f->cap_blocks, f->nblocks + 1, sizeof(*grown), 16) : NULL;
    if (!grown) { me_fail(af_builder(f), "async frame: cannot grow block table"); return -1; }
    f->blocks = grown;
    f->blocks[f->nblocks] = (AfBlockInfo){0};
    return (AfBlock)f->nblocks++;
}

void af_place(AfFunc *f, AfBlock block) {
    if (!af_closed(f) || !af_block_ok(f, block)) return;
    AfBlockInfo *b = &f->blocks[block];
    if (b->funclet) { me_fail(af_builder(f), "async frame: block placed twice"); return; }
    bool local = !f->ended;
    for (size_t i = 0; i < f->nfixups && !local; ++i) local = f->fixups[i].block == block;
    if (!local) {
        /* Nothing in this funclet leads here: let the block be a funclet. */
        af_open(f, af_block_entry(f, block), AF_CONTINUE);
        b->own_entry = true;
    } else {
        af_resolve(f, block);
    }
    b->funclet = f->funclet;
    b->at = af_here(f);
    f->ended = false;
    af_poison(f, 0, 0, false, b->own_entry);
}

void af_jump(AfFunc *f, AfBlock block) {
    if (!af_closed(f) || !af_block_ok(f, block)) return;
    const AfBlockInfo *b = &f->blocks[block];
    if (b->funclet && b->funclet != f->funclet) {
        af_leave_to(f, block);
    } else {
        size_t at = me_emit_b_ph(af_builder(f), f->mod->text);
        if (b->funclet) af_patch(f, at, b->at);
        else af_fixup(f, at, block);
    }
    f->ended = true;
}

static void af_branch(AfFunc *f, uint32_t word, uint32_t invert, AfBlock block) {
    if (!af_block_ok(f, block)) return;
    const AfBlockInfo *b = &f->blocks[block];
    size_t at = af_here(f);
    if (b->funclet == f->funclet && at - b->at >= (1u << 20)) {
        /* Too far back for a conditional branch. */
        af_word(f, (word ^ invert) | 2u << 5);
        size_t far = me_emit_b_ph(af_builder(f), f->mod->text);
        af_patch(f, far, b->at);
        return;
    }
    af_word(f, word);
    if (b->funclet == f->funclet) af_patch(f, at, b->at);
    else af_fixup(f, at, block);
}

void af_branch_zero(AfFunc *f, int reg, bool is_64, bool if_zero, AfBlock block) {
    if (!af_closed(f) || !af_register(af_builder(f), reg, false)) return;
    af_branch(f, (is_64 ? 0xB4000000u : 0x34000000u) | (if_zero ? 0 : 1u << 24) | (uint32_t)reg,
              1u << 24, block);
}

void af_branch_cond(AfFunc *f, uint32_t cond, AfBlock block) {
    if (!af_closed(f)) return;
    if (cond > 13) { me_fail(af_builder(f), "async frame: invalid condition"); return; }
    af_branch(f, 0x54000000u | cond, 1, block);
}

/* ---- Functions ---- */

AfFunc *af_begin(AfModule *mod, const AfOptions *options) {
    MeBuilder *m = &mod->mod->me;
    if (!me_ok(m)) return NULL;
    if (mod->open) { me_fail(m, "async frame: function still open"); return NULL; }
    if (!options || !options->symbol || !*options->symbol || options->linkage > AF_WEAK_PRIVATE_EXTERN) {
        me_fail(m, "async frame: invalid function options");
        return NULL;
    }
    if (options->stack_bytes > AF_MAX_SCRATCH) {
        me_fail(m, "async frame: native scratch too large, use swift_task_alloc");
        return NULL;
    }
    if (options->incoming_bytes > INT32_MAX / 2) {
        me_fail(m, "async frame: too many stack arguments");
        return NULL;
    }
    AfFunc *f = calloc(1, sizeof(*f));
    if (!f) { me_fail(m, "async frame: out of memory"); return NULL; }
    f->mod = mod;
    f->options = *options;
    f->options.stack_bytes = (options->stack_bytes + 15) & ~15u;
    f->context_bytes = 16;              /* parent context, resume function */
    f->symbol = af_copy(m, options->symbol);
    mod->open = f;
    if (!f->symbol || !af_free_symbol(m, f->symbol)) return f;

    int t = mod->text;
    cg_emit_align_text(mod->mod);
    int index = me_def_here(m, f->symbol, t, options->linkage != AF_LOCAL,
                            options->linkage == AF_WEAK_PRIVATE_EXTERN,
                            options->linkage == AF_PRIVATE_EXTERN ||
                            options->linkage == AF_WEAK_PRIVATE_EXTERN);
    af_record(mod, &mod->entries, &mod->nentries, &mod->cap_entries, index);
    uint32_t bytes = (options->incoming_bytes + 15) & ~15u;
    AfMem slot = af_slot(f, bytes, 16);
    f->incoming = slot.off;
    for (uint32_t off = 0; off < bytes && me_ok(m); off += 16) {
        if (slot.off + off <= 504) {
            af_word(f, 0xA8C147F0u);    /* ldp x16, x17, [sp], #16 */
            af_word(f, 0xA90046D0u | ((slot.off + off) / 8) << 15);  /* stp x16, x17, [x22, #] */
        } else {
            /* sp must stay aligned while it is used as a base. */
            af_word(f, me_ldr_x_imm(17, 31, 8));
            af_store(m, t, 17, af_at(slot, off + 8), 8);
            af_word(f, 0xF84107F1u);    /* ldr x17, [sp], #16 */
            af_store(m, t, 17, af_at(slot, off), 8);
        }
    }
    af_open(f, f->symbol, AF_ENTRY);
    return f;
}

AfMem af_slot(AfFunc *f, uint32_t size, uint32_t align) {
    AfMem slot = { 22, 0 };
    if (!f || !me_ok(af_builder(f))) return slot;
    if (!align || align > 16 || (align & (align - 1))) {
        me_fail(af_builder(f), "async frame: unsupported slot alignment");
        return slot;
    }
    uint32_t off = (f->context_bytes + align - 1) & ~(align - 1);
    if (size > INT32_MAX - 32 || off > INT32_MAX - 32 - size) {
        me_fail(af_builder(f), "async frame: async context too large");
        return slot;
    }
    slot.off = off;
    f->context_bytes = off + size;
    return slot;
}

AfMem af_incoming_slot(AfFunc *f, uint32_t offset, uint32_t size) {
    AfMem slot = { 22, 0 };
    if (!f || !me_ok(af_builder(f))) return slot;
    if (offset > f->options.incoming_bytes || size > f->options.incoming_bytes - offset) {
        me_fail(af_builder(f), "async frame: no such stack argument");
        return slot;
    }
    slot.off = f->incoming + offset;
    return slot;
}

void af_incoming(AfFunc *f, int reg, uint32_t offset, uint32_t size) {
    if (!f) return;
    AfMem slot = af_incoming_slot(f, offset, size);
    if (af_ready(f)) af_load(af_builder(f), f->mod->text, reg, slot, size);
}

/* Blocks that other funclets reach but that started inside one get a separate
 * entry, which rebuilds the frame and branches into the middle. */
static void af_entries(AfFunc *f) {
    MeBuilder *m = af_builder(f);
    AfModule *mod = f->mod;
    for (size_t i = 0; i < f->nblocks && me_ok(m); ++i) {
        AfBlockInfo *b = &f->blocks[i];
        if (!b->entry || b->own_entry) continue;
        char body[32];
        do snprintf(body, sizeof(body), "l_async_block.%u", mod->unique++);
        while (me_find_sym(m, body) >= 0);
        int index = me_def(m, body, mod->text, b->at, false, false, false);
        if (index < 0) return;
        m->syms[index].is_alt_entry = true;
        af_open(f, b->entry, AF_CONTINUE);
        af_poison(f, 0, 0, false, true);
        me_emit_b(m, mod->text, body);
    }
}

static void af_descriptor(AfFunc *f) {
    MeBuilder *m = af_builder(f);
    size_t n = strlen(f->symbol);
    char *name = malloc(n + 3);
    if (!name) { me_fail(m, "async frame: out of memory"); return; }
    memcpy(name, f->symbol, n);
    memcpy(name + n, "Tu", 3);
    if (af_free_symbol(m, name)) {
        AfLinkage linkage = f->options.linkage;
        int s = f->mod->mod->secs.text_const;
        me_align(m, s, 3);
        me_def_here(m, name, s, linkage != AF_LOCAL, linkage == AF_WEAK_PRIVATE_EXTERN,
                    linkage == AF_PRIVATE_EXTERN || linkage == AF_WEAK_PRIVATE_EXTERN);
        me_emit_rel32(m, s, f->symbol, name, 0);
        me_emit_u32(m, s, (f->context_bytes + 15) & ~15u);
    }
    free(name);
}

bool af_end(AfFunc *f) {
    if (!f) return false;
    MeBuilder *m = af_builder(f);
    if (af_closed(f)) {
        if (!f->ended) me_fail(m, "async frame: the last path does not return");
        for (size_t i = 0; i < f->nblocks; ++i)
            if (!f->blocks[i].funclet) me_fail(m, "async frame: block was never placed");
        for (size_t i = 0; i < f->npoints; ++i)
            if (!f->points[i].placed) me_fail(m, "async frame: resume point was never used");
        if (me_ok(m)) af_close(f);
        if (me_ok(m)) af_entries(f);
        if (me_ok(m)) af_descriptor(f);
    }
    bool ok = me_ok(m);
    af_abandon(f);
    return ok;
}

void af_abandon(AfFunc *f) {
    if (!f) return;
    f->mod->open = NULL;
    free(f->symbol);
    free(f->blocks);
    free(f->fixups);
    free(f->points);
    free(f->stack);
    free(f);
}

void af_return(AfFunc *f) {
    if (!af_closed(f)) return;
    if (f->options.throws) af_word(f, me_movz_x(20, 0));
    af_word(f, me_ldr_x_imm(16, 22, 8));
    af_leave(f);
    af_word(f, 0xD61F0200u);            /* br x16 */
    f->ended = true;
}

void af_throw(AfFunc *f) {
    if (!af_closed(f)) return;
    if (!f->options.throws) {
        me_fail(af_builder(f), "async frame: throw in a nonthrowing function");
        return;
    }
    af_word(f, me_ldr_x_imm(16, 22, 8));
    af_leave(f);
    af_word(f, 0xD61F0200u);
    f->ended = true;
}

void af_unreachable(AfFunc *f) {
    if (!af_closed(f)) return;
    af_word(f, 0xD4200020u);            /* brk #1 */
    f->ended = true;
}

/* ---- Calls ---- */

void af_call_begin(AfFunc *f, AfCall *call, AfCallee callee) {
    if (!af_closed(f)) return;
    MeBuilder *m = af_builder(f);
    int t = f->mod->text;
    if (!call || (callee.kind == AF_CALLEE_SYMBOL && (!callee.symbol || !*callee.symbol)) ||
        callee.kind > AF_CALLEE_CLOSURE || (callee.results >> 1 & 15) > 8 || callee.results >> 5 > 8) {
        me_fail(m, "async frame: invalid callee");
        return;
    }
    if (!f->has_call_slots) {
        f->child = af_slot(f, 8, 8);
        f->entry = af_slot(f, 8, 8);
        f->has_call_slots = true;
    }
    *call = (AfCall){ .callee = callee, .context = f->child, .entry = f->entry, .open = true };
    f->call = call;
    f->callee = callee;
    f->nstack = 0;
    f->resume = af_name(f, "TQ");

    if (callee.kind == AF_CALLEE_SYMBOL) {
        af_symbol(m, t, 8, callee.symbol);
    } else {
        if (!af_base(m, callee.mem)) return;
        /* A closure context is read when x20 is due. Only a base that lives
         * until then can wait. */
        f->closure = af_at(callee.mem, 8);
        f->reload_self = callee.mem.base == 22 || callee.mem.base == 31;
        if (callee.kind == AF_CALLEE_CLOSURE && !f->reload_self) {
            if (!f->self.base) f->self = af_slot(f, 8, 8);
            int reg = callee.mem.base == 9 ? 10 : 9;
            af_move(m, t, true, false, reg, f->closure, 3, 17);
            af_move(m, t, false, false, reg, f->self, 3, 17);
            f->closure = f->self;
        }
        af_move(m, t, true, false, 8, callee.mem, 3, 17);
    }
    af_word(f, 0xB9800109u);            /* ldrsw x9, [x8] */
    af_word(f, 0x8B090109u);            /* add x9, x8, x9 */
    af_store(m, t, 9, f->entry, 8);
    af_word(f, me_ldrw_imm(0, 8, 4));
    me_emit_bl(m, t, "_swift_task_alloc");
    if (f->resume) me_emit_adr_sym(m, t, 8, f->resume);
    af_word(f, 0xA9002016u);            /* stp x22, x8, [x0] */
    af_store(m, t, 0, f->child, 8);
    af_poison(f, 0, 0, false, false);
}

static bool af_call_ok(AfFunc *f, const AfCall *call) {
    return af_ready(f) && ((call && call == f->call && call->open) ||
                           me_fail(af_builder(f), "async frame: the call is not open"));
}

void af_call_stack(AfFunc *f, AfCall *call, uint32_t offset, AfMem from, uint32_t size) {
    if (!af_call_ok(f, call)) return;
    MeBuilder *m = af_builder(f);
    if (from.base != 22) {
        me_fail(m, "async frame: a stack argument must be in a context slot");
        return;
    }
    if (offset > INT32_MAX / 2 || size > INT32_MAX / 2) {
        me_fail(m, "async frame: too many stack arguments");
        return;
    }
    AfStackArg *grown = me_grow(f->stack, &f->cap_stack, f->nstack + 1, sizeof(*grown), 8);
    if (!grown) { me_fail(m, "async frame: cannot grow argument table"); return; }
    f->stack = grown;
    f->stack[f->nstack++] = (AfStackArg){ from, offset, size };
    if (offset + size > call->stack_bytes) call->stack_bytes = offset + size;
}

void af_call_end(AfFunc *f, AfCall *call) {
    if (!af_call_ok(f, call)) return;
    MeBuilder *m = af_builder(f);
    int t = f->mod->text;
    if (f->callee.kind == AF_CALLEE_CLOSURE) af_move(m, t, true, false, 20, f->closure, 3, 16);
    af_load(m, t, 16, f->entry, 8);
    if (f->nstack) af_mov(m, t, 17, 22);
    af_move(m, t, true, false, 22, f->child, 3, 9);
    af_leave(f);
    /* The callee pops its stack arguments, so they end where our frame did.
     * They are written now, because our own frame record was there. */
    uint32_t left = (call->stack_bytes + 15) & ~15u;
    for (; left >= 4096; left -= 4096) {
        af_word(f, me_sub_imm(31, 31, 1) | (1u << 22));
        af_word(f, 0xF90003FFu);        /* str xzr, [sp] */
    }
    if (left) af_word(f, me_sub_imm(31, 31, left));
    for (size_t i = 0; i < f->nstack && me_ok(m); ++i) {
        AfStackArg arg = f->stack[i];
        AfMem from = { 17, arg.from.off }, to = { 31, arg.offset };
        for (uint32_t done = 0; done < arg.size && me_ok(m);) {
            unsigned shift = 3;
            while ((1u << shift) > arg.size - done) --shift;
            af_move(m, t, true, false, 9, af_at(from, done), shift, 10);
            af_move(m, t, false, false, 9, af_at(to, done), shift, 10);
            done += 1u << shift;
        }
    }
    af_word(f, 0xD61F0200u);            /* br x16 */
    call->open = false;
    f->call = NULL;
    f->ended = true;

    af_open(f, f->resume, AF_RETURN);
    bool known = f->callee.results & 1;
    unsigned gp = known ? f->callee.results >> 1 & 15 : 8, fp = known ? f->callee.results >> 5 : 8;
    /* Results live below the frame while the callee's context is freed.
     * x20 survives the runtime call. */
    unsigned pairs = (gp + 1) / 2, wide = (fp + 1) / 2;
    uint32_t bytes = 16 * pairs + 32 * wide;
    if (bytes) af_word(f, me_sub_imm(31, 31, bytes));
    for (unsigned i = 0; i < wide; ++i)     /* stp q2i, q2i+1, [sp, #32i] */
        af_word(f, 0xAD0003E0u | (2 * i) << 15 | (2 * i + 1) << 10 | 2 * i);
    for (unsigned i = 0; i < pairs; ++i)    /* stp x2i, x2i+1, [sp, #] */
        af_word(f, 0xA90003E0u | (4 * wide + 2 * i) << 15 | (2 * i + 1) << 10 | 2 * i);
    af_load(m, t, 0, f->child, 8);
    me_emit_bl(m, t, "_swift_task_dealloc");
    for (unsigned i = 0; i < wide; ++i)
        af_word(f, 0xAD4003E0u | (2 * i) << 15 | (2 * i + 1) << 10 | 2 * i);
    for (unsigned i = 0; i < pairs; ++i)
        af_word(f, 0xA94003E0u | (4 * wide + 2 * i) << 15 | (2 * i + 1) << 10 | 2 * i);
    if (bytes) af_word(f, me_add_imm(31, 31, bytes));
    af_poison(f, gp, fp, f->callee.throws, true);
}

/* ---- Other suspensions ---- */

AfResume af_resume_point(AfFunc *f) {
    if (!f || !me_ok(af_builder(f))) return -1;
    AfPoint *grown = f->npoints < INT32_MAX - 1 ?
        me_grow(f->points, &f->cap_points, f->npoints + 1, sizeof(*grown), 8) : NULL;
    if (!grown) { me_fail(af_builder(f), "async frame: cannot grow resume table"); return -1; }
    f->points = grown;
    f->points[f->npoints] = (AfPoint){ .symbol = af_name(f, "TY") };
    return (AfResume)++f->npoints;      /* from 1, so that zero is no point */
}

static AfPoint *af_point(AfFunc *f, AfResume at) {
    if (at < 1 || (size_t)at > f->npoints) {
        me_fail(af_builder(f), "async frame: invalid resume point");
        return NULL;
    }
    return &f->points[at - 1];
}

void af_resume_address(AfFunc *f, int reg, AfResume at) {
    if (!af_ready(f) || !af_register(af_builder(f), reg, false)) return;
    AfPoint *point = af_point(f, at);
    if (!point) return;
    if (point->symbol) me_emit_adr_sym(af_builder(f), f->mod->text, reg, point->symbol);
    point->used = true;
}

void af_suspend(AfFunc *f, const AfSuspend *how) {
    if (!af_closed(f)) return;
    MeBuilder *m = af_builder(f);
    int t = f->mod->text;
    if (!how || !how->symbol || !*how->symbol || how->resume_reg < -1 || how->context_reg < -1 ||
        (how->resume_reg >= 0 && !af_register(m, how->resume_reg, false)) ||
        (how->context_reg >= 0 && !af_register(m, how->context_reg, false)) ||
        (how->resume_reg >= 0 && how->resume_reg == how->context_reg)) {
        me_fail(m, "async frame: invalid suspension");
        return;
    }
    const char *resume;
    if (how->at > 0) {
        AfPoint *point = af_point(f, how->at);
        if (!point) return;
        if (point->placed) { me_fail(m, "async frame: resume point used twice"); return; }
        if (!point->used && how->resume_reg < 0) {
            me_fail(m, "async frame: the resume address was never taken");
            return;
        }
        point->placed = true;
        resume = point->symbol;
    } else {
        if (how->resume_reg < 0) {
            me_fail(m, "async frame: suspension without a resume address");
            return;
        }
        resume = af_name(f, how->resumes_callee ? "TQ" : "TY");
    }
    if (!resume) return;
    if (how->resume_reg >= 0) me_emit_adr_sym(m, t, how->resume_reg, resume);
    if (how->context_reg >= 0) af_mov(m, t, how->context_reg, 22);
    af_leave(f);
    me_emit_b(m, t, how->symbol);
    f->ended = true;
    af_open(f, resume, how->resumes_callee ? AF_RETURN : AF_CONTINUE);
    af_poison(f, 8, 8, true, true);
}

void af_hop(AfFunc *f, AfMem executor) {
    if (!af_closed(f) || !af_base(af_builder(f), executor)) return;
    MeBuilder *m = af_builder(f);
    int t = f->mod->text;
    bool second = executor.base != 2;
    af_load(m, t, second ? 2 : 1, af_at(executor, second ? 8 : 0), 8);
    af_load(m, t, second ? 1 : 2, af_at(executor, second ? 0 : 8), 8);
    const char *resume = af_name(f, "TY");
    if (!resume) return;
    me_emit_adr_sym(m, t, 0, resume);
    af_leave(f);
    me_emit_b(m, t, "_swift_task_switch");
    f->ended = true;
    af_open(f, resume, AF_CONTINUE);
    af_poison(f, 0, 0, false, true);
}
