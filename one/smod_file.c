/* smod_file.c: see smod_file.h. */
#include "smod_file.h"

#include <stdlib.h>

const uint8_t smod_magic[4] = {0xE2, 0x9C, 0xA8, 0x0E};

const char *smod_fields(uint32_t code) {
    switch (code) {
#define SMOD(code, name, fields) case code: return fields;
#include "smod_format.def"
#undef SMOD
        default: return code >= SMOD_ATTR_FIRST && code < SMOD_CODE_COUNT ? "implicit:n" : NULL;
    }
}

static bool bad(SmodFile *f, const char *why) {
    if (!f->why) f->why = f->bits.why ? f->bits.why : why;
    return false;
}

/* ---- The blocks ---- */

static uint64_t op(const BitsRecord *r, uint32_t i) { return i < r->count ? r->ops[i] : 0; }

static void options_record(SmodFile *f, const BitsRecord *r) {
    enum { IS_TESTABLE = 7, RESILIENCE = 8, PACKAGE = 15, ABI_NAME = 20 };
    if (r->code == IS_TESTABLE) f->testable = true;
    if (r->code == RESILIENCE) f->resilient = op(r, 0) != 0;
    if (r->code == PACKAGE) f->package = r->blob;
    if (r->code == ABI_NAME) f->abi_name = r->blob;
}

static void control_record(SmodFile *f, const BitsRecord *r) {
    switch (r->code) {
        case 1:
            f->major = (uint32_t)op(r, 0);
            f->minor = (uint32_t)op(r, 1);
            f->compiler = r->blob;
            break;
        case 2: f->name = r->blob; break;
        case 3: f->target = r->blob; break;
        case 4: f->sdk = r->blob; break;
        case 5: f->revision = r->blob; break;
        case 7: f->channel = r->blob; break;
        case 8: f->sdk_version = r->blob; break;
        default: break;
    }
}

static void input_record(SmodFile *f, const BitsRecord *r) {
    if (r->code == 1) {
        *ONE_PUSH(f->arena, &f->imports) = (SmodImport){(uint32_t)op(r, 0), op(r, 1) != 0, op(r, 2) != 0, r->blob};
    } else if (r->code == 2) {
        *ONE_PUSH(f->arena, &f->links) = (SmodLink){(uint32_t)op(r, 0), op(r, 1) != 0, r->blob};
    }
}

static const uint64_t *keep(SmodFile *f, const BitsRecord *r) {
    uint64_t *out = ONE_NEW_N(f->arena, uint64_t, r->count);
    if (r->count) memcpy(out, r->ops, r->count * sizeof *out);
    return out;
}

static void index_record(SmodFile *f, const BitsRecord *r) {
    if (r->code >= SMOD_I_LIMIT) return;
    f->index[r->code].items = keep(f, r);
    f->index[r->code].count = r->count;
    f->index[r->code].blob = r->blob;
    if (r->code >= SMOD_K_LIMIT) return;
    f->tables[r->code] = (struct SmodTable){f->index[r->code].items, r->count, NULL};
}

typedef void (*OnRecord)(SmodFile *, const BitsRecord *);

/* Records of the block that is open, up to its end; blocks in it are passed over but for `inner`. */
static bool walk(SmodFile *f, OnRecord on, uint32_t inner, OnRecord on_inner) {
    for (;;) {
        BitsRecord r;
        switch (bits_next(&f->bits, &r)) {
            case BITS_RECORD: on(f, &r); break;
            case BITS_BLOCK:
                if (!on_inner || f->bits.block != inner) bits_skip(&f->bits);
                else if (!bits_enter(&f->bits) || !walk(f, on_inner, 0, NULL)) return bad(f, "damaged");
                break;
            case BITS_END_BLOCK: return true;
            case BITS_END: case BITS_BAD: return bad(f, "a block does not end");
        }
    }
}

static void image_record(SmodFile *f, const BitsRecord *r) { f->image = r->blob; }
static void identifier_record(SmodFile *f, const BitsRecord *r) { f->identifiers = r->blob; }

/* The abbreviations of this block stand between its first records: all of it is passed once, without looking at the
 * records, so that any of them can be read afterwards. */
static bool enter_decls(SmodFile *f) {
    BitsReader *b = &f->bits;
    if (!bits_enter(b)) return bad(f, "damaged");
    uint32_t depth = b->levels.count;
    for (;;) {
        BitsRecord r;
        BitsLevel level = b->levels.items[depth - 1];
        BitsEvent e = bits_next(b, &r);
        if (e == BITS_RECORD) {
            f->decls = b->levels.items[depth - 1];
            /* Every file writes its abbreviations before the first record. */
            bits_leave(b);
            break;
        }
        if (e == BITS_END_BLOCK) {
            f->decls = level;
            break;
        }
        if (e != BITS_BLOCK) return bad(f, "damaged");
        bits_skip(b);
    }
    f->decls_end = f->decls.end;
    return true;
}

static int by_number(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static bool index_starts(SmodFile *f) {
    uint64_t n = 0;
    for (uint32_t k = 0; k < SMOD_K_LIMIT; k++) if (k != SMOD_I_IDENTIFIERS && f->tables[k].at) n += f->tables[k].count;
    f->starts = ONE_NEW_N(f->arena, uint64_t, n + 1);
    static const uint8_t kinds[] = {SMOD_K_TYPE, SMOD_K_DECL, SMOD_K_CONTEXT, SMOD_K_SIG, SMOD_K_ENV, SMOD_K_CONF,
                                    SMOD_K_ABSTRACT, SMOD_K_PACK, SMOD_K_LAYOUT, SMOD_K_SUBS, SMOD_K_CLANG};
    for (uint32_t k = 0; k < sizeof kinds; k++) {
        struct SmodTable *t = &f->tables[kinds[k]];
        for (uint32_t i = 0; i < t->count; i++) f->starts[f->start_count++] = t->at[i];
        t->read = ONE_NEW_N(f->arena, SmodEntity, t->count);
    }
    qsort(f->starts, f->start_count, sizeof *f->starts, by_number);
    return true;
}

bool smod_open(SmodFile *f, Arena *arena, const void *data, size_t size) {
    *f = (SmodFile){.arena = arena};
    BitsReader *b = &f->bits;
    if (!bits_open(b, arena, data, size, smod_magic)) return bad(f, "damaged");
    BitsRecord r;
    BitsEvent e;
    while ((e = bits_next(b, &r)) == BITS_BLOCK && b->block != SMOD_BLOCK_MODULE) bits_skip(b);
    if (e != BITS_BLOCK || !bits_enter(b)) return bad(f, "there is no module in it");
    bool has_decls = false;
    while ((e = bits_next(b, &r)) != BITS_END_BLOCK) {
        if (e == BITS_RECORD) continue;
        if (e != BITS_BLOCK) return bad(f, "damaged");
        bool ok = true;
        switch (b->block) {
            case SMOD_BLOCK_CONTROL:
                ok = bits_enter(b) && walk(f, control_record, SMOD_BLOCK_OPTIONS, options_record);
                if (ok && (f->major != SMOD_MAJOR || f->minor != SMOD_MINOR)) return bad(f, "it has another version of the format");
                break;
            case SMOD_BLOCK_INPUT: ok = bits_enter(b) && walk(f, input_record, 0, NULL); break;
            case SMOD_BLOCK_DECLS: ok = enter_decls(f); has_decls = true; break;
            case SMOD_BLOCK_IDENTIFIERS: ok = bits_enter(b) && walk(f, identifier_record, 0, NULL); break;
            case SMOD_BLOCK_INDEX: ok = bits_enter(b) && walk(f, index_record, 0, NULL); break;
            case SMOD_BLOCK_IMAGE: ok = bits_enter(b) && walk(f, image_record, 0, NULL); break;
            default: bits_skip(b); break;
        }
        if (!ok) return bad(f, "damaged");
    }
    if (!has_decls || !f->name.len) return bad(f, "it is not complete");
    /* bits_seek needs the block of declarations open. */
    *ONE_PUSH(arena, &b->levels) = f->decls;
    return index_starts(f);
}

/* ---- Entities ---- */

static uint64_t end_of(const SmodFile *f, uint64_t at) {
    uint32_t low = 0, high = f->start_count;
    while (low < high) {
        uint32_t mid = low + (high - low) / 2;
        if (f->starts[mid] <= at) low = mid + 1; else high = mid;
    }
    return low < f->start_count ? f->starts[low] : f->decls_end;
}

const SmodEntity *smod_entity(SmodFile *f, SmodKind kind, uint64_t number) {
    if (!number) return NULL;
    struct SmodTable *t = &f->tables[kind];
    if (number > t->count) return bad(f, "a record names something that is not in the file"), NULL;
    SmodEntity *e = &t->read[number - 1];
    if (e->count) return e;
    uint64_t at = t->at[number - 1], end = end_of(f, at);
    BitsReader *b = &f->bits;
    if (!bits_seek(b, at)) return bad(f, "damaged"), NULL;
    ONE_VEC(BitsRecord) records = {0};
    while (b->at < end) {
        BitsRecord r;
        BitsEvent event = bits_next(b, &r);
        if (event == BITS_END_BLOCK) {
            *ONE_PUSH(f->arena, &b->levels) = f->decls;
            break;
        }
        if (event != BITS_RECORD) return bad(f, "an index names a place where no record begins"), NULL;
        r.ops = keep(f, &r);
        *ONE_PUSH(f->arena, &records) = r;
    }
    if (!records.count) return bad(f, "an index names a place where no record begins"), NULL;
    *e = (SmodEntity){records.items, records.count};
    return e;
}

bool smod_identifier(SmodFile *f, uint64_t number, StrView *out) {
    *out = (StrView){0};
    if (number < SMOD_ID_FIRST) return true;
    number -= SMOD_ID_FIRST;
    if (number >= f->index[SMOD_I_IDENTIFIERS].count) return bad(f, "a record names an identifier that is not in the file");
    uint64_t at = f->index[SMOD_I_IDENTIFIERS].items[number];
    if (at >= f->identifiers.len) return bad(f, "an identifier lies outside of the file");
    const char *s = f->identifiers.ptr + at, *end = memchr(s, 0, f->identifiers.len - at);
    if (!end) return bad(f, "an identifier does not end");
    *out = sv_make(s, (uint32_t)(end - s));
    return true;
}

const BitsRecord *smod_find(const SmodEntity *e, uint32_t code) {
    for (uint32_t i = 0; e && i < e->count; i++) if (e->records[i].code == code) return &e->records[i];
    return NULL;
}

const BitsRecord *smod_main(const SmodEntity *e) {
    for (uint32_t i = 0; e && i < e->count; i++) {
        uint32_t c = e->records[i].code;
        if (c < SMOD_ATTR_FIRST && !(c >= SMOD_LOCAL_DISCRIMINATOR && c <= SMOD_DESERIALIZATION_SAFETY) && c != SMOD_ERROR_FLAG &&
            c != SMOD_ABI_ONLY_COUNTERPART && c != SMOD_DECL_NAME_REF) return &e->records[i];
    }
    return NULL;
}
