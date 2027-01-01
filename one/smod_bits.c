/* smod_bits.c: see smod_bits.h. */
#include "smod_bits.h"

enum { OP_LITERAL = 0, OP_FIXED, OP_VBR, OP_ARRAY, OP_CHAR6, OP_BLOB };
enum { ID_END = 0, ID_BLOCK, ID_DEFINE, ID_PLAIN, ID_FIRST };
enum { INFO_BLOCK = 0, INFO_SET = 1, INFO_BLOCK_NAME = 2, INFO_CODE_NAME = 3 };

/* ---- Reading ---- */

static bool bad(BitsReader *r, const char *why) {
    if (!r->why) r->why = why;
    r->at = r->size;
    return false;
}

static uint64_t limit(const BitsReader *r) {
    return r->levels.count ? r->levels.items[r->levels.count - 1].end : r->size;
}

static bool fixed(BitsReader *r, uint32_t n, uint64_t *out) {
    if (n > 64 || n > r->size - r->at) return bad(r, "the file ends within a record");
    uint64_t v = 0;
    for (uint32_t got = 0; got < n;) {
        uint32_t shift = (uint32_t)(r->at & 7), take = 8 - shift;
        if (take > n - got) take = n - got;
        v |= (uint64_t)((r->data[r->at >> 3] >> shift) & ((1u << take) - 1)) << got;
        got += take;
        r->at += take;
    }
    *out = v;
    return true;
}

static bool vbr(BitsReader *r, uint32_t n, uint64_t *out) {
    uint64_t v = 0, part, more = (uint64_t)1 << (n - 1);
    for (uint32_t shift = 0;; shift += n - 1) {
        if (!fixed(r, n, &part)) return false;
        uint64_t low = part & (more - 1);
        if (low && (shift > 63 || (low << shift) >> shift != low)) return bad(r, "a number has more than 64 bits");
        if (shift < 64) v |= low << shift;
        if (!(part & more)) break;
    }
    *out = v;
    return true;
}

static bool align(BitsReader *r) {
    uint64_t at = (r->at + 31) & ~(uint64_t)31;
    if (at > r->size) return bad(r, "the file ends within a record");
    r->at = at;
    return true;
}

static bool scalar(BitsReader *r, BitsOp op, uint64_t *out) {
    switch (op.kind) {
    case OP_LITERAL: *out = op.value; return true;
    case OP_FIXED: *out = 0; return !op.value || fixed(r, (uint32_t)op.value, out);
    case OP_VBR: *out = 0; return !op.value || vbr(r, (uint32_t)op.value, out);
    case OP_CHAR6:
        if (!fixed(r, 6, out)) return false;
        *out = (uint8_t)"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._"[*out];
        return true;
    default: return bad(r, "an abbreviation has a field of an unknown kind");
    }
}

static BitsInfo *info_of(BitsReader *r, uint32_t block, bool make) {
    for (uint32_t i = 0; i < r->infos.count; i++)
        if (r->infos.items[i].block == block) return &r->infos.items[i];
    if (!make) return NULL;
    BitsInfo *info = ONE_PUSH(r->arena, &r->infos);
    info->block = block;
    return info;
}

static bool define(BitsReader *r, BitsAbbrevs *to) {
    uint64_t n, x;
    if (!vbr(r, 5, &n)) return false;
    if (!n || n > r->size - r->at) return bad(r, "an abbreviation has no fields");
    BitsAbbrev a = {.ops = ONE_NEW_N(r->arena, BitsOp, n), .count = (uint32_t)n};
    for (uint32_t i = 0; i < a.count; i++) {
        BitsOp *op = &a.ops[i];
        if (!fixed(r, 1, &x)) return false;
        if (x) {
            if (!vbr(r, 8, &op->value)) return false;
            continue;
        }
        if (!fixed(r, 3, &x)) return false;
        op->kind = (uint8_t)x;
        if (x == OP_FIXED || x == OP_VBR) {
            if (!vbr(r, 5, &op->value)) return false;
            if (op->value > 64 || (x == OP_VBR && op->value == 1)) return bad(r, "an abbreviation has a field of an impossible width");
        } else if (x == OP_ARRAY) {
            if (i + 2 != a.count) return bad(r, "an abbreviation has an array that is not at its end");
        } else if (x == OP_BLOB) {
            if (i + 1 != a.count) return bad(r, "an abbreviation has a blob that is not at its end");
        } else if (x != OP_CHAR6) {
            return bad(r, "an abbreviation has a field of an unknown kind");
        }
    }
    const BitsOp *last = &a.ops[a.count - 1];
    if (a.count > 1 && a.ops[a.count - 2].kind == OP_ARRAY && (last->kind == OP_ARRAY || last->kind == OP_BLOB))
        return bad(r, "an abbreviation has an array of arrays");
    if (a.ops[0].kind == OP_ARRAY || a.ops[0].kind == OP_BLOB) return bad(r, "an abbreviation has no code");
    *ONE_PUSH(r->arena, to) = a;
    return true;
}

/* One record; its code is the first number read. */
static bool record(BitsReader *r, uint64_t id, BitsRecord *out) {
    const BitsLevel *level = &r->levels.items[r->levels.count - 1];
    uint64_t code, n, x;
    r->ops.count = 0;
    out->has_blob = false;
    out->blob = (StrView){0};
    if (id == ID_PLAIN) {
        if (!vbr(r, 6, &code) || !vbr(r, 6, &n)) return false;
        if (n > (r->size - r->at) / 6) return bad(r, "a record is longer than the file");
        for (uint64_t i = 0; i < n; i++) {
            if (!vbr(r, 6, &x)) return false;
            *ONE_PUSH(r->arena, &r->ops) = x;
        }
    } else {
        if (id - ID_FIRST >= level->abbrevs.count) return bad(r, "a record uses an abbreviation that is not defined");
        const BitsAbbrev *a = &level->abbrevs.items[id - ID_FIRST];
        if (!scalar(r, a->ops[0], &code)) return false;
        for (uint32_t i = 1; i < a->count; i++) {
            BitsOp op = a->ops[i];
            if (op.kind == OP_ARRAY) {
                BitsOp item = a->ops[i + 1];
                if (!vbr(r, 6, &n)) return false;
                uint64_t least = item.kind == OP_CHAR6 ? 6 : item.kind == OP_LITERAL ? 0 : item.value;
                if (least ? n > (r->size - r->at) / least : n > UINT16_MAX) return bad(r, "a record is longer than the file");
                for (uint64_t k = 0; k < n; k++) {
                    if (!scalar(r, item, &x)) return false;
                    *ONE_PUSH(r->arena, &r->ops) = x;
                }
                break;
            }
            if (op.kind == OP_BLOB) {
                if (!vbr(r, 6, &n) || !align(r)) return false;
                if (n > (r->size - r->at) / 8 || n > UINT32_MAX) return bad(r, "a record is longer than the file");
                out->blob = sv_make((const char *)r->data + r->at / 8, (uint32_t)n);
                out->has_blob = true;
                r->at += n * 8;
                if (!align(r)) return false;
                break;
            }
            if (!scalar(r, op, &x)) return false;
            *ONE_PUSH(r->arena, &r->ops) = x;
        }
    }
    if (code > UINT32_MAX) return bad(r, "a record has an impossible code");
    out->code = (uint32_t)code;
    out->ops = r->ops.items;
    out->count = r->ops.count;
    return true;
}

static StrView letters(BitsReader *r, const BitsRecord *rec, uint32_t from) {
    if (rec->count <= from) return (StrView){0};
    char *s = one_alloc(r->arena, rec->count - from + 1);
    for (uint32_t i = from; i < rec->count; i++) s[i - from] = (char)rec->ops[i];
    return sv_make(s, rec->count - from);
}

/* Block 0 tells about the others and is read when it is met. */
static bool read_info(BitsReader *r) {
    if (!bits_enter(r)) return false;
    uint32_t depth = r->levels.count, about = UINT32_MAX;
    for (;;) {
        BitsLevel *level = &r->levels.items[depth - 1];
        uint64_t id;
        BitsRecord rec;
        if (r->at >= level->end || !fixed(r, level->width, &id)) return bad(r, "the block of names does not end");
        if (id == ID_END) {
            r->at = level->end;
            r->levels.count--;
            return true;
        }
        if (id == ID_BLOCK) return bad(r, "the block of names has a block in it");
        if (id == ID_DEFINE) {
            if (about == UINT32_MAX) return bad(r, "an abbreviation belongs to no block");
            if (!define(r, &info_of(r, about, true)->abbrevs)) return false;
            continue;
        }
        if (!record(r, id, &rec)) return false;
        if (rec.code == INFO_SET && rec.count && rec.ops[0] < UINT32_MAX) {
            about = (uint32_t)rec.ops[0];
        } else if (about != UINT32_MAX && rec.code == INFO_BLOCK_NAME) {
            info_of(r, about, true)->name = letters(r, &rec, 0);
        } else if (about != UINT32_MAX && rec.code == INFO_CODE_NAME && rec.count) {
            BitsInfo *info = info_of(r, about, true);
            uint32_t code = (uint32_t)rec.ops[0];
            StrView name = letters(r, &rec, 1);
            ONE_PUSH(r->arena, &info->codes)->code = code;
            info->codes.items[info->codes.count - 1].name = name;
        }
    }
}

bool bits_open(BitsReader *r, Arena *arena, const void *data, size_t size, const uint8_t magic[4]) {
    *r = (BitsReader){.arena = arena, .data = data, .size = (uint64_t)size * 8, .at = 32};
    if (size < 4 || memcmp(data, magic, 4)) return bad(r, "the file does not begin like one of its kind");
    if (size % 4) return bad(r, "the file is cut off");
    return true;
}

BitsEvent bits_next(BitsReader *r, BitsRecord *out) {
    for (;;) {
        uint64_t id, block, width, words;
        if (r->why) return BITS_BAD;
        if (r->at >= limit(r)) {
            if (!r->levels.count) return BITS_END;
            return bad(r, "a block does not end"), BITS_BAD;
        }
        if (!fixed(r, r->levels.count ? r->levels.items[r->levels.count - 1].width : 2, &id)) return BITS_BAD;
        switch (id) {
        case ID_END:
            if (!r->levels.count) return bad(r, "a block ends that did not begin"), BITS_BAD;
            if (!align(r)) return BITS_BAD;
            if (r->at != limit(r)) return bad(r, "a block has another size than it says"), BITS_BAD;
            r->levels.count--;
            return BITS_END_BLOCK;
        case ID_BLOCK:
            if (!vbr(r, 8, &block) || !vbr(r, 4, &width) || !align(r) || !fixed(r, 32, &words)) return BITS_BAD;
            if (width < 2 || width > 32 || block >= UINT32_MAX) return bad(r, "a block has an impossible head"), BITS_BAD;
            if (words > (limit(r) - r->at) / 32) return bad(r, "a block is longer than what it lies in"), BITS_BAD;
            r->block = (uint32_t)block;
            r->block_width = (uint32_t)width;
            r->block_end = r->at + words * 32;
            if (block != INFO_BLOCK) return BITS_BLOCK;
            if (!read_info(r)) return BITS_BAD;
            continue;
        case ID_DEFINE:
            if (!r->levels.count) return bad(r, "an abbreviation belongs to no block"), BITS_BAD;
            if (!define(r, &r->levels.items[r->levels.count - 1].abbrevs)) return BITS_BAD;
            continue;
        default:
            if (!r->levels.count) return bad(r, "a record belongs to no block"), BITS_BAD;
            return record(r, id, out) ? BITS_RECORD : BITS_BAD;
        }
    }
}

bool bits_enter(BitsReader *r) {
    if (r->why) return false;
    BitsLevel level = {.block = r->block, .width = r->block_width, .end = r->block_end};
    const BitsInfo *info = info_of(r, r->block, false);
    for (uint32_t i = 0; info && i < info->abbrevs.count; i++) *ONE_PUSH(r->arena, &level.abbrevs) = info->abbrevs.items[i];
    *ONE_PUSH(r->arena, &r->levels) = level;
    return true;
}

void bits_skip(BitsReader *r) {
    if (!r->why) r->at = r->block_end;
}

bool bits_seek(BitsReader *r, uint64_t at) {
    if (r->why) return false;
    if (!r->levels.count || at >= limit(r)) return bad(r, "an index names a place that is not in its block");
    r->at = at;
    return true;
}

void bits_leave(BitsReader *r) {
    if (r->why || !r->levels.count) return;
    r->at = limit(r);
    r->levels.count--;
}

StrView bits_block_name(const BitsReader *r, uint32_t block) {
    for (uint32_t i = 0; i < r->infos.count; i++)
        if (r->infos.items[i].block == block) return r->infos.items[i].name;
    return (StrView){0};
}

StrView bits_code_name(const BitsReader *r, uint32_t block, uint32_t code) {
    for (uint32_t i = 0; i < r->infos.count; i++) {
        const BitsInfo *info = &r->infos.items[i];
        for (uint32_t k = 0; info->block == block && k < info->codes.count; k++)
            if (info->codes.items[k].code == code) return info->codes.items[k].name;
    }
    return (StrView){0};
}

/* ---- Writing ---- */

static void put(BitsWriter *w, uint64_t v, uint32_t n) {
    for (uint32_t done = 0; done < n;) {
        uint32_t take = n - done > 32 ? 32 : n - done;
        w->word |= ((v >> done) & (((uint64_t)1 << take) - 1)) << w->held;
        w->held += take;
        done += take;
        while (w->held >= 8) {
            *ONE_PUSH(w->arena, &w->bytes) = (uint8_t)w->word;
            w->word >>= 8;
            w->held -= 8;
        }
    }
}

static void put_vbr(BitsWriter *w, uint64_t v, uint32_t n) {
    uint64_t more = (uint64_t)1 << (n - 1);
    for (; v >= more; v >>= n - 1) put(w, (v & (more - 1)) | more, n);
    put(w, v, n);
}

static void put_align(BitsWriter *w) {
    uint32_t over = (uint32_t)(bits_at(w) & 31);
    if (over) put(w, 0, 32 - over);
}

uint64_t bits_at(const BitsWriter *w) {
    return (uint64_t)w->bytes.count * 8 + w->held;
}

void bits_start(BitsWriter *w, Arena *arena, const uint8_t magic[4]) {
    *w = (BitsWriter){.arena = arena, .width = 2};
    for (int i = 0; i < 4; i++) put(w, magic[i], 8);
}

void bits_begin(BitsWriter *w, uint32_t block) {
    enum { WIDTH = 5 };                 /* room for 28 shapes of blobs */
    put(w, ID_BLOCK, w->width);
    put_vbr(w, block, 8);
    put_vbr(w, WIDTH, 4);
    put_align(w);
    ONE_PUSH(w->arena, &w->levels)->size_at = w->bytes.count;
    w->levels.items[w->levels.count - 1].width = w->width;
    w->levels.items[w->levels.count - 1].shapes = w->shapes.count;
    put(w, 0, 32);
    w->width = WIDTH;
}

void bits_end(BitsWriter *w) {
    put(w, ID_END, w->width);
    put_align(w);
    uint32_t at = w->levels.items[--w->levels.count].size_at, words = (w->bytes.count - at) / 4 - 1;
    for (int i = 0; i < 4; i++) w->bytes.items[at + (uint32_t)i] = (uint8_t)(words >> (8 * i));
    w->width = w->levels.items[w->levels.count].width;
    w->shapes.count = w->levels.items[w->levels.count].shapes;
}

void bits_record(BitsWriter *w, uint32_t code, const uint64_t *ops, uint32_t count) {
    put(w, ID_PLAIN, w->width);
    put_vbr(w, code, 6);
    put_vbr(w, count, 6);
    for (uint32_t i = 0; i < count; i++) put_vbr(w, ops[i], 6);
}

static void define_blob(BitsWriter *w, uint32_t numbers) {
    enum { VBR = 6 };
    put(w, ID_DEFINE, w->width);
    put_vbr(w, numbers + 2, 5);
    for (uint32_t i = 0; i <= numbers; i++) {
        put(w, 0, 1);
        put(w, OP_VBR, 3);
        put_vbr(w, VBR, 5);
    }
    put(w, 0, 1);
    put(w, OP_BLOB, 3);
    *ONE_PUSH(w->arena, &w->shapes) = numbers;
}
uint32_t bits_define(BitsWriter *w, uint32_t numbers) {
    uint32_t first = w->levels.items[w->levels.count - 1].shapes, i = first;
    while (i < w->shapes.count && w->shapes.items[i] != numbers) i++;
    if (i == w->shapes.count) define_blob(w, numbers);
    return ID_FIRST + i - first;
}
void bits_blob(BitsWriter *w, uint32_t code, const uint64_t *ops, uint32_t count, const void *blob, size_t size) {
    enum { VBR = 6 };
    put(w, bits_define(w, count), w->width);
    put_vbr(w, code, VBR);
    for (uint32_t i = 0; i < count; i++) put_vbr(w, ops[i], VBR);
    put_vbr(w, size, 6);
    put_align(w);
    for (size_t i = 0; i < size; i++) put(w, ((const uint8_t *)blob)[i], 8);
    put_align(w);
}
