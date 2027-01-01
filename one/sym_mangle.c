/*
 * sym_mangle.c: writes names from types, declarations and signatures (sym_priv.h).
 *
 * The grammar is the stock compiler's. tests/one/P16 takes tens of thousands of stock symbols apart and has them written
 * again by this file, so a rule here is one that those symbols show.
 */
#include "sym_priv.h"

#include "avail_words.h"

#include "lexer.h"

#include "sdk_image.h"

#include <stdlib.h>
#include <string.h>

/* ---- Hashed table ---- */

static uint32_t mix(uint32_t h, uint64_t v) {
    v = (v ^ h) * 0x9E3779B97F4A7C15ull;
    return (uint32_t)(v >> 32);
}

static uint32_t key_hash(SymKey k) {
    uint32_t h = k.text ? sv_hash(sv_make(k.a, k.n)) : mix(k.n, (uint64_t)(uintptr_t)k.a);
    return mix(mix(h, (uint64_t)(uintptr_t)k.b), k.tag);
}

static bool key_equal(const SymKey *a, const SymKey *b) {
    if (a->text != b->text || a->n != b->n || a->b != b->b || a->tag != b->tag) return false;
    return a->text ? memcmp(a->a, b->a, a->n) == 0 : a->a == b->a;
}

static SymSlot *find_slot(const SymMap *m, const SymKey *k, uint32_t hash) {
    uint32_t i = hash & (m->cap - 1u);
    while (m->slots[i].stamp == m->stamp && (m->slots[i].hash != hash || !key_equal(&m->slots[i].key, k)))
        i = (i + 1u) & (m->cap - 1u);
    return &m->slots[i];
}

const void *sym_map_get(const SymMap *m, SymKey key) {
    if (!m->count) return NULL;
    const SymSlot *s = find_slot(m, &key, key_hash(key));
    return s->stamp == m->stamp ? s->value : NULL;
}

void sym_map_put(Arena *arena, SymMap *m, SymKey key, const void *value) {
    if (!m->stamp) m->stamp = 1;
    if (m->count * 2u >= m->cap) {
        SymMap old = *m;
        m->cap = old.cap ? old.cap * 2u : 32u;
        m->slots = ONE_NEW_N(arena, SymSlot, m->cap);
        for (uint32_t i = 0; i < old.cap; i++)
            if (old.slots[i].stamp == old.stamp) *find_slot(m, &old.slots[i].key, old.slots[i].hash) = old.slots[i];
    }
    uint32_t hash = key_hash(key);
    SymSlot *s = find_slot(m, &key, hash);
    if (s->stamp != m->stamp) m->count++;
    *s = (SymSlot){key, value, hash, m->stamp};
}

void sym_map_clear(SymMap *m) {
    m->count = 0;
    m->stamp++;
}

/* ---- Text ---- */

static void put_bytes(SymM *m, const char *s, uint32_t n) {
    if (m->len + n + 1u > m->cap) {
        uint32_t cap = m->cap ? m->cap * 2u : 256u;
        while (cap < m->len + n + 1u) cap *= 2u;
        char *text = one_alloc(m->cx->module->arena, cap);
        if (m->len) memcpy(text, m->text, m->len);
        m->text = text;
        m->cap = cap;
    }
    if (n) memcpy(m->text + m->len, s, n);
    m->len += n;
    m->text[m->len] = '\0';
}

void sym_put(SymM *m, const char *text) { put_bytes(m, text, (uint32_t)strlen(text)); }

static void put_char(SymM *m, char c) { put_bytes(m, &c, 1); }

static void put_number(SymM *m, uint64_t n) {
    char digits[24];
    uint32_t at = sizeof(digits);
    do digits[--at] = (char)('0' + n % 10u);
    while (n /= 10u);
    put_bytes(m, digits + at, (uint32_t)sizeof(digits) - at);
}

void sym_put_index(SymM *m, uint32_t i) {
    if (i) put_number(m, i - 1u);
    put_char(m, '_');
}

SymTable *sym_table(OneCx *cx) {
    if (!cx->module->symbols) cx->module->symbols = (struct SymTable *)ONE_NEW(cx->module->arena, SymTable);
    return (SymTable *)cx->module->symbols;
}

SymM *sym_begin(OneCx *cx) {
    SymTable *table = sym_table(cx);
    SymM *m = table->free;
    if (m) table->free = m->next;
    else m = ONE_NEW(cx->module->arena, SymM);
    SymM fresh = {.cx = cx, .text = m->text, .cap = m->cap, .subs = m->subs};
    *m = fresh;
    sym_map_clear(&m->subs);
    sym_put(m, "$s");
    return m;
}

const char *sym_end(SymM *m) {
    SymTable *table = sym_table(m->cx);
    const char *name = m->bad ? NULL : arena_copy_bytes(m->cx->module->arena, m->text, m->len + 1u);
    m->next = table->free;
    table->free = m;
    return name;
}

const char *sym_known(OneCx *cx, SymKey key) { return sym_map_get(&sym_table(cx)->names, key); }

const char *sym_keep(OneCx *cx, SymKey key, const char *name) {
    if (name) sym_map_put(cx->module->arena, &sym_table(cx)->names, key, name);
    return name;
}

/* ---- Substitutions ---- */

/* Writes `letters`, joined with the substitution before it if that is possible. `std`: a declaration of the standard
 * library, with one or two letters; those only join their own kind. */
static void put_letters(SymM *m, const char *letters, bool std) {
    uint32_t n = (uint32_t)strlen(letters);
    if (m->merge_count && m->merge_count < 2048u && m->len == m->merge_at + m->merge_len && m->merge_std == std) {
        if (m->merge_width == n && memcmp(m->text + m->len - n, letters, n) == 0) {
            m->merge_count++;
            m->len = m->merge_at;
            put_number(m, m->merge_count);
            put_bytes(m, letters, n);
            m->merge_len = m->len - m->merge_at;
            return;
        }
        if (!std) {
            m->text[m->len - 1u] = (char)(m->text[m->len - 1u] - 'A' + 'a');
            m->merge_at = m->len;
            m->merge_len = m->merge_count = 1;
            put_bytes(m, letters, n);
            return;
        }
    }
    put_char(m, std ? 'S' : 'A');
    m->merge_at = m->len;
    m->merge_len = m->merge_width = n;
    m->merge_count = 1;
    m->merge_std = std;
    put_bytes(m, letters, n);
}

static bool try_sub(SymM *m, SymKey key) {
    const char *number = sym_map_get(&m->subs, key);
    if (!number) return false;
    uint32_t i = (uint32_t)((uintptr_t)number - 1u);
    if (i < 26u) {
        put_letters(m, (const char[]){(char)('A' + i), '\0'}, false);
    } else {
        put_char(m, 'A');
        sym_put_index(m, i - 26u);
    }
    return true;
}

static void add_sub(SymM *m, SymKey key) {
    sym_map_put(m->cx->module->arena, &m->subs, key, (const char *)(uintptr_t)++m->sub_count);
}

static SymKey ptr_key(const void *p) { return sym_key(p, NULL, 0, 0); }

/* T.Name with and without its protocol are different types to the grammar, also inside other types. */
static SymKey type_key(SymM *m, const Ty *t);

/* ---- Identifiers ---- */

static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_upper(char c) { return c >= 'A' && c <= 'Z'; }
static bool is_plain(char c) { return c == '_' || c == '$' || is_digit(c) || (c >= 'a' && c <= 'z') || is_upper(c); }

/* The next code point of `s`, which moves on. UINT32_MAX: not UTF-8. */
static uint32_t next_code_point(StrView *s) {
    static const uint32_t kLeast[] = {0, 0x80, 0x800, 0x10000};
    unsigned char c = (unsigned char)s->ptr[0];
    uint32_t more = c < 0x80 ? 0 : c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
    uint32_t v = more ? c & (0x3Fu >> more) : c;
    if (more >= s->len || (c >= 0x80 && c < 0xC0) || c >= 0xF8) return UINT32_MAX;
    for (uint32_t i = 1; i <= more; i++) {
        unsigned char part = (unsigned char)s->ptr[i];
        if ((part & 0xC0) != 0x80) return UINT32_MAX;
        v = v << 6 | (part & 0x3Fu);
    }
    if (v < kLeast[more] || v > 0x10FFFF || (v >= 0xD800 && v < 0xE000)) return UINT32_MAX;
    *s = sv_make(s->ptr + more + 1u, s->len - more - 1u);
    return v;
}

/* The code points of a name, with characters that no symbol may hold moved out of the way. False: not UTF-8. */
static bool code_points(StrView s, uint32_t *out, uint32_t *count) {
    *count = 0;
    while (s.len) {
        uint32_t v = next_code_point(&s);
        if (v == UINT32_MAX) return false;
        out[(*count)++] = v < 0x80 && !is_plain((char)v) ? v + 0xD800u : v;
    }
    return true;
}

/* Punycode with the letters of the mangling: a-z for 0-25, A-J for 26-35, '_' as delimiter. */
static void put_punycode(SymM *m, StrView s) {
    uint32_t *cp = ONE_NEW_N(m->cx->scratch, uint32_t, s.len), count;
    if (!code_points(s, cp, &count)) {
        m->bad = true;
        return;
    }
    char *out = one_alloc(m->cx->scratch, (size_t)s.len * 8u + 16u);
    uint32_t len = 0;
    for (uint32_t i = 0; i < count; i++)
        if (cp[i] < 0x80) out[len++] = (char)cp[i];
    uint32_t basic = len, done = len, next = 0x80, delta = 0, bias = 72;
    if (basic) out[len++] = '_';
    while (done < count) {
        uint32_t least = UINT32_MAX;
        for (uint32_t i = 0; i < count; i++)
            if (cp[i] >= next && cp[i] < least) least = cp[i];
        delta += (least - next) * (done + 1u);
        next = least;
        for (uint32_t i = 0; i < count; i++) {
            if (cp[i] < next) delta++;
            if (cp[i] != next) continue;
            uint32_t q = delta;
            for (uint32_t k = 36;; k += 36) {
                uint32_t t = k <= bias ? 1u : k >= bias + 26u ? 26u : k - bias;
                uint32_t digit = q < t ? q : t + (q - t) % (36u - t);
                out[len++] = (char)(digit < 26u ? 'a' + digit : 'A' + digit - 26u);
                if (q < t) break;
                q = (q - t) / (36u - t);
            }
            delta = done == basic ? delta / 700u : delta / 2u;
            delta += delta / (done + 1u);
            uint32_t k = 0;
            for (; delta > 455u; k += 36u) delta /= 35u;
            bias = k + 36u * delta / (delta + 38u);
            delta = 0;
            done++;
        }
        delta++;
        next++;
    }
    sym_put(m, "00");
    put_number(m, len);
    if (is_digit(out[0]) || out[0] == '_') put_char(m, '_');
    put_bytes(m, out, len);
}

typedef struct WordUse { uint32_t at, word; } WordUse;

/* A word that the name so far, or this identifier, has already. Words of this identifier are still relative to it. */
static uint32_t find_word(const SymM *m, StrView s, StrView word, uint32_t old_count) {
    for (uint32_t w = 0; w < m->word_count; w++) {
        const char *text = w < old_count ? m->text : s.ptr;
        if (m->words[w].len == word.len && memcmp(text + m->words[w].at, word.ptr, word.len) == 0) return w;
    }
    return UINT32_MAX;
}

/* Remembers the new words of `s` and lists the places where it repeats one. */
static uint32_t split_words(SymM *m, StrView s, WordUse *uses) {
    uint32_t old_count = m->word_count, count = 0, start = 0;
    bool inside = false;
    for (uint32_t i = 0; i <= s.len; i++) {
        char c = i < s.len ? s.ptr[i] : '\0';
        if (inside && (c == '_' || c == '\0' || (!is_upper(s.ptr[i - 1u]) && is_upper(c)))) {
            StrView word = sv_make(s.ptr + start, i - start);
            uint32_t w = find_word(m, s, word, old_count);
            if (w != UINT32_MAX) uses[count++] = (WordUse){start, w};
            else if (word.len >= 2u && m->word_count < 26u) m->words[m->word_count++] = (SymWord){start, word.len};
            inside = false;
        }
        if (!inside && c != '\0' && c != '_' && !is_digit(c)) {
            inside = true;
            start = i;
        }
    }
    return count;
}

/* An identifier that is not in the name yet, with the words that are written as letters. */
static void put_new_ident(SymM *m, StrView s) {
    bool plain = s.len > 0 && !is_digit(s.ptr[0]);
    for (uint32_t i = 0; i < s.len; i++) plain &= is_plain(s.ptr[i]);
    if (!plain) {
        put_punycode(m, s);
        return;
    }
    uint32_t moved = m->word_count;
    WordUse stack_uses[32];
    const uint32_t max_uses = s.len / 2u + 2u;
    WordUse *uses = max_uses <= 32u ? stack_uses : ONE_NEW_N(m->cx->scratch, WordUse, max_uses);
    uint32_t use_count = split_words(m, s, uses), at = 0;
    if (use_count) put_char(m, '0');
    for (uint32_t u = 0; u <= use_count; u++) {
        uint32_t stop = u < use_count ? uses[u].at : s.len;
        if (at < stop) {
            put_number(m, stop - at);
            /* A piece can only start with a digit if a word ends before it, and words include their digits. */
            for (; moved < m->word_count && m->words[moved].at < stop; moved++) m->words[moved].at += m->len - at;
            put_bytes(m, s.ptr + at, stop - at);
            at = stop;
        }
        if (u == use_count) break;
        at += m->words[uses[u].word].len;
        bool last = u + 1u == use_count;
        put_char(m, (char)((last ? 'A' : 'a') + uses[u].word));
        if (last && at == s.len) put_char(m, '0');
    }
}

/* Whole identifiers count as substitutions. */
void sym_put_ident(SymM *m, StrView name) {
    if (!name.len) {
        m->bad = true;
        return;
    }
    SymKey key = {name.ptr, NULL, name.len, 1, true};
    if (try_sub(m, key)) return;
    add_sub(m, key);
    put_new_ident(m, name);
}

/* Whether the name can stand in the source without backticks, but for keywords. */
static bool is_word(StrView s) {
    bool plain = !is_digit(s.ptr[0]);
    for (uint32_t i = 0; i < s.len && plain; i++) plain = is_plain(s.ptr[i]);
    if (plain || s.ptr[0] == '$') return true;
    Lexer lexer;
    lexer_init(&lexer, s.ptr, s.len);
    Token first = lexer_next(&lexer);
    return first.kind == TOK_IDENT && first.start == 0 && first.len == s.len;
}

/* `two words` has its backticks in symbols, though not in the name of the declaration, and spaces that do not break. */
const char *sym_source_name(OneCx *cx, StrView name) {
    if (!name.len || is_word(name)) return arena_copy_bytes(cx->module->arena, name.ptr, name.len);
    OneText text = {.arena = cx->module->arena};
    one_text(&text, "`");
    for (uint32_t i = 0, end; i < name.len; i = end + 1u) {
        for (end = i; end < name.len && name.ptr[end] != ' '; end++) {}
        one_text(&text, "%.*s%s", (int)(end - i), name.ptr + i, end < name.len ? "\u00A0" : "");
    }
    one_text(&text, "`");
    return text.items;
}

void sym_put_source_ident(SymM *m, StrView name) {
    sym_put_ident(m, !name.len || is_word(name) ? name : sv_from_cstr(sym_source_name(m->cx, name)));
}

/* ---- Declarations of types ---- */

static void put_module_name_sv(SymM *m, StrView name) {
    if (!name.len || !name.ptr) m->bad = true;
    else if (sv_eq_cstr(name, "Swift")) put_char(m, 's');
    else if (sv_eq_cstr(name, "__C")) sym_put(m, "So");
    else sym_put_ident(m, name);
}

static void put_module_name(SymM *m, const char *name) {
    if (!name) m->bad = true;
    else put_module_name_sv(m, sv_from_cstr(name));
}

void sym_put_module(SymM *m, const Dcl *module) { put_module_name(m, dcl_module_abi_name(m->cx, module)); }

/* `@_originallyDefinedIn(module: "Old", iOS 17.0)`: a declaration that moved keeps its old name. "Old;Library" adds the
 * library that had it, which symbols do not name. */
static StrView old_module(const OneCx *cx, const Dcl *d) {
    const AvailTarget target = {.platform = cx->options->platform};
    for (; d && d->kind != DCL_MODULE; d = d->parent)
        for (uint32_t i = 0; d->ast && i < d->ast->attrs.count; i++) {
            const AstAttr *a = &d->ast->attrs.items[i];
            if (!sv_eq_cstr(a->name, "@_originallyDefinedIn") || !avail_names_platform(a->raw_args, &target)) continue;
            const char *start = memchr(a->raw_args.ptr, '"', a->raw_args.len);
            const char *end = start ? memchr(start + 1, '"', a->raw_args.len - (size_t)(start + 1 - a->raw_args.ptr)) : NULL;
            if (!end) continue;
            const char *library = memchr(start, ';', (size_t)(end - start));
            if (library) end = library;
            return sv_make(start + 1, (uint32_t)(end - start - 1));
        }
    return sv_empty();
}

const char *sym_module_name(OneCx *cx, const Dcl *d) {
    StrView old = old_module(cx, d);
    return old.len ? one_printf(cx->module->arena, "%.*s", (int)old.len, old.ptr) : dcl_module_abi_name(cx, dcl_module_of(d));
}

void sym_put_module_of(SymM *m, const Dcl *d) {
    StrView old = old_module(m->cx, d);
    if (old.len) put_module_name_sv(m, old);
    else sym_put_module(m, dcl_module_of(d));
}

static bool is_named(const Dcl *d) { return dcl_is_type(d) || d->kind == DCL_PROTOCOL; }

/* The short names are part of the grammar, not a choice of ours. Sorted by name. */
typedef struct Standard { const char *name, *letters; } Standard;
static const Standard kSwift[] = {
    {"Array", "Sa"}, {"AutoreleasingUnsafeMutablePointer", "SA"}, {"BidirectionalCollection", "SK"},
    {"BinaryFloatingPoint", "SB"}, {"BinaryInteger", "Sz"}, {"Bool", "Sb"}, {"Character", "SJ"},
    {"ClosedRange", "SN"}, {"Collection", "Sl"}, {"Comparable", "SL"}, {"Decodable", "Se"},
    {"DefaultIndices", "SI"}, {"Dictionary", "SD"}, {"Double", "Sd"}, {"Encodable", "SE"}, {"Equatable", "SQ"},
    {"Float", "Sf"}, {"FloatingPoint", "SF"}, {"Hashable", "SH"}, {"Int", "Si"}, {"IteratorProtocol", "St"},
    {"MutableCollection", "SM"}, {"Numeric", "Sj"}, {"ObjectIdentifier", "SO"}, {"Optional", "Sq"},
    {"RandomAccessCollection", "Sk"}, {"RandomNumberGenerator", "SG"}, {"Range", "Sn"}, {"RangeExpression", "SX"},
    {"RangeReplaceableCollection", "Sm"}, {"RawRepresentable", "SY"}, {"Sequence", "ST"}, {"Set", "Sh"},
    {"SignedInteger", "SZ"}, {"Strideable", "Sx"}, {"String", "SS"}, {"StringProtocol", "Sy"}, {"Substring", "Ss"},
    {"UInt", "Su"}, {"UnsafeBufferPointer", "SR"}, {"UnsafeMutableBufferPointer", "Sr"},
    {"UnsafeMutablePointer", "Sp"}, {"UnsafeMutableRawBufferPointer", "Sw"}, {"UnsafeMutableRawPointer", "Sv"},
    {"UnsafePointer", "SP"}, {"UnsafeRawBufferPointer", "SW"}, {"UnsafeRawPointer", "SV"},
    {"UnsignedInteger", "SU"},
};
static const Standard kConcurrency[] = {
    {"Actor", "ScA"}, {"AsyncIteratorProtocol", "ScI"}, {"AsyncSequence", "Sci"}, {"AsyncStream", "ScS"},
    {"AsyncThrowingStream", "Scs"}, {"CancellationError", "ScE"}, {"CheckedContinuation", "ScC"},
    {"Executor", "ScF"}, {"MainActor", "ScM"}, {"SerialExecutor", "Scf"}, {"Task", "ScT"},
    {"TaskExecutor", "Sch"}, {"TaskGroup", "ScG"}, {"TaskPriority", "ScP"}, {"ThrowingTaskGroup", "Scg"},
    {"UnownedJob", "ScJ"}, {"UnownedSerialExecutor", "Sce"}, {"UnsafeContinuation", "Scc"},
    {"UnsafeCurrentTask", "Sct"},
};

static int by_name(const void *key, const void *item) {
    const StrView *name = key;
    const char *other = ((const Standard *)item)->name;
    int c = strncmp(name->ptr, other, name->len);
    return c ? c : other[name->len] ? -1 : 0;
}

const char *sym_standard(OneCx *cx, const Dcl *d) {
    if (!is_named(d) || !d->parent || d->parent->kind != DCL_MODULE) return NULL;
    const char *module = dcl_module_abi_name(cx, d->parent);
    /* symbols call the concurrency library "Swift" too */
    if (!module || strcmp(module, "Swift") != 0) return NULL;
    const Standard *found =
        bsearch(&d->name, kSwift, sizeof(kSwift) / sizeof(*kSwift), sizeof(*kSwift), by_name);
    if (!found)
        found = bsearch(&d->name, kConcurrency, sizeof(kConcurrency) / sizeof(*kConcurrency), sizeof(*kSwift), by_name);
    return found ? found->letters : NULL;
}

static bool put_standard(SymM *m, const Dcl *d) {
    const char *s = sym_standard(m->cx, d);
    if (!s) return false;
    put_letters(m, s + 1, true);
    return true;
}

/* A C type is a `V` if it has a tag; one that only a typedef names is an `a`, whatever it was imported as. */
static const char *tag_kind(const SdkForeign *f) {
    if (f->flags & SDK_FOREIGN_TAGGED) return "V";
    if (!f->c_type || !f->c_type[0]) return NULL;
    /* of an enum this is the type of its numbers */
    bool tagged = strncmp(f->c_type, "struct ", 7) == 0 || strncmp(f->c_type, "union ", 6) == 0 ||
                  strncmp(f->c_type, "enum ", 5) == 0;
    return tagged ? "V" : "a";
}

bool sym_foreign_type(OneCx *cx, const Dcl *d, SymForeign *out) {
    const SdkForeign *f = is_named(d) || d->kind == DCL_TYPEALIAS ? dcl_foreign(cx, d) : NULL;
    if (!f || !f->c_name || !f->c_name[0]) return false;
    *out = (SymForeign){f->c_name, "So", NULL};
    switch (f->kind) {
    case SDK_FOREIGN_OBJC_CLASS: out->kind = "C"; break;
    case SDK_FOREIGN_OBJC_PROTOCOL: out->kind = "P"; break;
    case SDK_FOREIGN_NEWTYPE:
    case SDK_FOREIGN_TYPEDEF:
    case SDK_FOREIGN_CF_CLASS: out->kind = "a"; break;
    case SDK_FOREIGN_STRUCT:
    case SDK_FOREIGN_UNION:
    case SDK_FOREIGN_ENUM:
    case SDK_FOREIGN_OPTION_SET: out->kind = tag_kind(f); break;
    case SDK_FOREIGN_ERROR_ENUM:
        /* the struct that is made around the codes; the codes themselves are the C enum */
        if (d->kind == DCL_STRUCT) {
            out->module = "SC";
            out->kind = "LeV";
        } else {
            out->kind = tag_kind(f);
        }
        break;
    default: break;
    }
    return out->kind != NULL;
}

bool sym_foreign_inside(OneCx *cx, const Dcl *d) {
    const SdkForeign *f = dcl_foreign(cx, d), *p = f && d->parent && is_named(d->parent) ? dcl_foreign(cx, d->parent) : NULL;
    return p && (f->kind == SDK_FOREIGN_STRUCT || f->kind == SDK_FOREIGN_UNION) && (!f->c_name || !f->c_name[0]) &&
           (p->kind == SDK_FOREIGN_STRUCT || p->kind == SDK_FOREIGN_UNION);
}

/* `innermost`: the entity's own type or extension, not one further out. */
static void put_type_context(SymM *m, const Dcl *type_or_ext, bool innermost);

static void put_nominal_in(SymM *m, const Dcl *d, bool innermost) {
    if (!is_named(d)) {
        m->bad = true;
        return;
    }
    if (put_standard(m, d) || try_sub(m, ptr_key(d))) return;
    SymForeign foreign;
    if (sym_foreign_type(m->cx, d, &foreign)) {
        sym_put(m, foreign.module);
        sym_put_ident(m, sv_from_cstr(foreign.name));
        sym_put(m, foreign.kind);
    } else if (sym_foreign_inside(m->cx, d)) {
        put_nominal_in(m, d->parent, false);
        sym_put_name(m, d);
        sym_put(m, "V");
    } else if (dcl_foreign(m->cx, d)) {
        m->bad = true;
    } else {
        const Dcl *p = d->parent;
        if (p && (is_named(p) || p->kind == DCL_EXTENSION)) put_type_context(m, p, innermost);
        else sym_put_context(m, d);
        sym_put_name(m, d);
        static const char *const kLetters[DCL_KIND_COUNT] = {
            [DCL_STRUCT] = "V", [DCL_ENUM] = "O", [DCL_CLASS] = "C", [DCL_ACTOR] = "C", [DCL_PROTOCOL] = "P",
        };
        sym_put(m, kLetters[d->kind]);
    }
    add_sub(m, ptr_key(d));
}

void sym_put_nominal(SymM *m, const Dcl *type) { put_nominal_in(m, type, true); }

void sym_put_protocol(SymM *m, const Dcl *p) {
    if (put_standard(m, p)) return;
    SymForeign foreign;
    if (sym_foreign_type(m->cx, p, &foreign)) {
        sym_put(m, foreign.module);
        sym_put_ident(m, sv_from_cstr(foreign.name));
    } else if (dcl_foreign(m->cx, p)) {
        m->bad = true;
    } else {
        sym_put_context(m, p);
        sym_put_name(m, p);
    }
}

/* ---- Signatures ---- */

static bool has_inverse(const GenParam *p) { return p->not_copyable || p->not_escapable; }

/* The parts of a signature that one name spells out. */
typedef struct SigParts {
    const GenSig *sig;
    const GenSig *outer;           /* requirements that hold there are left out */
    uint32_t first_depth;          /* parameters from here on are counted and described */
    uint32_t inverse_depth;        /* the same for `~Copyable` */
    bool any_inverse;
} SigParts;

static bool same_req(const GenReq *a, const GenReq *b) {
    return a->kind == b->kind && a->subject == b->subject && a->proto == b->proto && a->type == b->type;
}

/* The parameter at the root of T, T.A or T.A.B; NULL for anything else. */
static const Ty *root_param(const Ty *t) {
    while (t->kind == TY_ASSOC) t = t->as.assoc.base;
    return t->kind == TY_PARAM ? t : NULL;
}

static bool mentions_depth(const Ty *t, uint32_t depth) {
    const Ty *root = root_param(t);
    return root && root->as.param.depth >= depth;
}

/* Whether the signature around already demands it. */
static bool holds_in(SymM *m, const GenReq *r, const GenSig *outer) {
    if (!outer) return false;
    for (uint32_t i = 0; i < outer->req_count; i++)
        if (same_req(r, &outer->reqs[i])) return true;
    const Ty *root = root_param(r->subject);
    if (!root || mentions_depth(r->subject, outer->depth_count)) return false;
    /* T.A means nothing where T need not conform to the protocol of A */
    const Ty *subject = ty_reduce(m->cx, r->subject, outer);
    if (!ty_known(subject)) return false;
    if (r->kind == GEN_CONFORMS) {
        const Conf *conf;
        TyAnswer a = ty_conforms(m->cx, subject, r->proto, outer, &conf);
        if (a == TY_CANNOT_TELL) m->bad = true;
        return a == TY_YES;
    }
    if (r->kind == GEN_SAME_TYPE && r->type && !mentions_depth(r->type, outer->depth_count))
        return subject == ty_reduce(m->cx, r->type, outer);
    return false;
}

static uint32_t first_param(const GenSig *sig, uint32_t depth) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < depth && i < sig->depth_count; i++) n += sig->depth_counts[i];
    return n;
}

static void param_place(const GenSig *sig, uint32_t ordinal, uint32_t *depth, uint32_t *index) {
    for (*depth = 0, *index = ordinal; *index >= sig->depth_counts[*depth]; ++*depth) *index -= sig->depth_counts[*depth];
}

static void put_place(SymM *m, uint32_t depth, uint32_t index) {
    if (depth) {
        put_char(m, 'd');
        sym_put_index(m, depth - 1u);
        sym_put_index(m, index);
    } else if (index) {
        sym_put_index(m, index - 1u);
    } else {
        put_char(m, 'z');
    }
}

static void put_param_place(SymM *m, const Ty *param) { put_place(m, param->as.param.depth, param->as.param.index); }

/* ---- Names of associated types ---- */

/* The protocols that a dependent type conforms to, for a base in question and all types that they follow from. */
typedef struct Protos { ONE_VEC(const Dcl *) v; } Protos;
typedef struct Class { const Ty *t; Protos protos; } Class;
typedef struct Classes { ONE_VEC(Class) v; } Classes;

static bool is_marker(const Dcl *p) { return (p->flags & DCL_F_MARKER) != 0; }

static bool add_proto(SymM *m, Protos *out, const Dcl *p) {
    if (is_marker(p)) return false;
    for (uint32_t i = 0; i < out->v.count; i++)
        if (out->v.items[i] == p) return false;
    *ONE_PUSH(m->cx->scratch, &out->v) = p;
    return true;
}

/* Whether `t` is `base` followed by the names of `path`, a type under the Self of a protocol. */
static bool same_path(const Ty *t, const Ty *base, const Ty *path) {
    for (; path->kind == TY_ASSOC; path = path->as.assoc.base, t = t->as.assoc.base)
        if (t->kind != TY_ASSOC || !sv_eq(t->as.assoc.assoc->name, path->as.assoc.assoc->name)) return false;
    return t == base;
}

/* What the protocols of `base`, inherited ones included, demand of `t`, a member of it. The list grows as we walk it. */
static bool add_implied(SymM *m, uint32_t base, uint32_t t, Classes *all) {
    bool grew = false;
    for (uint32_t i = 0; i < all->v.items[base].protos.v.count; i++) {
        const DclReq *reqs;
        uint32_t count;
        if (!dcl_requirements(m->cx, all->v.items[base].protos.v.items[i], &reqs, &count)) {
            m->bad = true;
            return false;
        }
        for (uint32_t k = 0; k < count; k++) {
            if (reqs[k].kind == DCL_REQ_BASE) grew |= add_proto(m, &all->v.items[base].protos, reqs[k].proto);
            else if (reqs[k].kind == DCL_REQ_ASSOC_CONF &&
                     same_path(all->v.items[t].t, all->v.items[base].t, reqs[k].subject))
                grew |= add_proto(m, &all->v.items[t].protos, reqs[k].proto);
        }
    }
    return grew;
}

static uint32_t class_of(const Classes *all, const Ty *t) {
    for (uint32_t i = 0; i < all->v.count; i++)
        if (all->v.items[i].t == t) return i;
    return UINT32_MAX;
}

static void add_class(SymM *m, Classes *all, const Ty *t) {
    if (root_param(t) && class_of(all, t) == UINT32_MAX) ONE_PUSH(m->cx->scratch, &all->v)->t = t;
}

static bool share(SymM *m, Classes *all, uint32_t from, uint32_t to) {
    bool grew = false;
    for (uint32_t i = 0; i < all->v.items[from].protos.v.count; i++)
        grew |= add_proto(m, &all->v.items[to].protos, all->v.items[from].protos.v.items[i]);
    return grew;
}

/* `t`, the bases it is a member of, and what the signature makes equal to one of them; then their protocols, until
 * nothing is new: `Self == Self.Iterator` makes Self an iterator. */
static void find_classes(SymM *m, const Ty *t, Classes *all) {
    const GenSig *sig = m->sig;
    add_class(m, all, t);
    for (uint32_t i = 0; i < all->v.count; i++) {
        const Ty *u = all->v.items[i].t;
        if (u->kind == TY_ASSOC) add_class(m, all, u->as.assoc.base);
        for (uint32_t k = 0; k < sig->req_count; k++) {
            if (sig->reqs[k].kind != GEN_SAME_TYPE) continue;
            if (sig->reqs[k].subject == u) add_class(m, all, sig->reqs[k].type);
            if (sig->reqs[k].type == u) add_class(m, all, sig->reqs[k].subject);
        }
    }
    for (uint32_t k = 0; k < sig->req_count; k++) {
        uint32_t at = sig->reqs[k].kind == GEN_CONFORMS ? class_of(all, sig->reqs[k].subject) : UINT32_MAX;
        if (at != UINT32_MAX) add_proto(m, &all->v.items[at].protos, sig->reqs[k].proto);
    }
    for (bool grew = true; grew && !m->bad;) {
        grew = false;
        for (uint32_t i = 0; i < all->v.count; i++)
            for (const Ty *base = all->v.items[i].t; base->kind == TY_ASSOC;) {
                base = base->as.assoc.base;
                grew |= add_implied(m, class_of(all, base), i, all);
            }
        for (uint32_t k = 0; k < sig->req_count; k++) {
            if (sig->reqs[k].kind != GEN_SAME_TYPE) continue;
            uint32_t a = class_of(all, sig->reqs[k].subject), b = class_of(all, sig->reqs[k].type);
            if (a == UINT32_MAX || b == UINT32_MAX) continue;
            grew |= share(m, all, a, b);
            grew |= share(m, all, b, a);
        }
    }
}

static bool inherits(SymM *m, const Dcl *p, const Dcl *from) {
    Protos all = {0};
    add_proto(m, &all, p);
    for (uint32_t i = 0; i < all.v.count && !m->bad; i++) {
        const DclReq *reqs;
        uint32_t count;
        if (!dcl_requirements(m->cx, all.v.items[i], &reqs, &count)) m->bad = true;
        else for (uint32_t k = 0; k < count; k++) {
            if (reqs[k].kind != DCL_REQ_BASE) continue;
            if (reqs[k].proto == from) return true;
            add_proto(m, &all, reqs[k].proto);
        }
    }
    return false;
}

/* A name needs its protocol unless the signature at hand demands at most one of the base. Marker protocols do not
 * count. */
static bool more_than_one(SymM *m, const Ty *base) {
    Classes classes = {0};
    find_classes(m, base, &classes);
    const Protos *all = &classes.v.items[0].protos;
    uint32_t left = 0;
    for (uint32_t i = 0; i < all->v.count; i++) {
        bool implied = false;
        for (uint32_t k = 0; k < all->v.count && !implied; k++)
            implied = k != i && inherits(m, all->v.items[k], all->v.items[i]);
        left += !implied;
    }
    return left > 1u;
}

static bool needs_protocol(SymM *m, const Ty *base) {
    if (!m->sig || (base->kind != TY_PARAM && base->kind != TY_ASSOC) || !root_param(base)) return true;
    /* The Self of `any P<Int>` has the place of the first parameter around, and stock asks about it there. It is no pack. */
    if (m->is_box_self && m->sig->param_count && m->sig->params[0].is_pack) return true;
    SymKey key = sym_key(m->sig, base, 0, SYM_N_NEEDS);
    const char *known = sym_known(m->cx, key);
    if (!known) known = more_than_one(m, base) ? "yes" : "no";
    if (!m->bad) sym_keep(m->cx, key, known);
    return known[0] == 'y';
}

/* A number for the names in `t` that are written with their protocol. */
static uint32_t spelling(SymM *m, const Ty *t, uint32_t h) {
    if (!t || !(t->flags & TY_HAS_ASSOC)) return h;
    switch (t->kind) {
    case TY_ASSOC: return spelling(m, t->as.assoc.base, mix(h, 1u + needs_protocol(m, t->as.assoc.base)));
    case TY_NOMINAL:
        for (uint32_t i = 0; i < t->as.nominal.arg_count; i++) h = spelling(m, t->as.nominal.args[i], mix(h, 0));
        return h;
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count; i++) h = spelling(m, t->as.tuple.elems[i].type, mix(h, 0));
        return h;
    case TY_FUNC:
        for (uint32_t i = 0; i < t->as.func.param_count; i++) h = spelling(m, t->as.func.params[i].type, mix(h, 0));
        return spelling(m, t->as.func.thrown, spelling(m, t->as.func.result, mix(h, 0)));
    case TY_PACK:
        for (uint32_t i = 0; i < t->as.pack.count; i++) h = spelling(m, t->as.pack.elems[i], mix(h, 0));
        return h;
    case TY_EXIST:
        for (uint32_t i = 0; i < t->as.exist.req_count; i++) h = spelling(m, t->as.exist.reqs[i].type, mix(h, 0));
        return h;
    case TY_OPAQUE:
        for (uint32_t i = 0; t->as.opaque.subs && i < t->as.opaque.subs->sig->param_count; i++)
            h = spelling(m, t->as.opaque.subs->types[i], mix(h, 0));
        return h;
    case TY_METATYPE:
    case TY_EXIST_META:
    case TY_PACK_EXPANSION:
    case TY_SELF: return spelling(m, t->as.inner, mix(h, 0));
    default: return h;
    }
}

/* The same pointer for the same text. */
static const char *same_text(SymM *m, StrView s) {
    SymKey key = {s.ptr, NULL, s.len, SYM_N_TEXT, true};
    const char *known = sym_known(m->cx, key);
    return known ? known : sym_keep(m->cx, key, s.ptr);
}

static SymKey type_key(SymM *m, const Ty *t) {
    /* T.Name that is written without its protocol is one type, whichever protocols have a Name */
    if (t->kind == TY_ASSOC && !needs_protocol(m, t->as.assoc.base))
        return sym_key(t->as.assoc.base, same_text(m, t->as.assoc.assoc->name), spelling(m, t->as.assoc.base, 1), 3);
    /* tag 0 is for declarations and 1 for text; a type without such names has one spelling */
    return sym_key(t, NULL, spelling(m, t, 1), 2);
}

/* By module, then by name: how a signature sorts its protocols. */
static bool sorts_before(const Dcl *a, const Dcl *b) {
    StrView x = dcl_module_of(a)->name, y = dcl_module_of(b)->name;
    if (sv_eq(x, y)) x = a->name, y = b->name;
    int c = memcmp(x.ptr, y.ptr, x.len < y.len ? x.len : y.len);
    return c ? c < 0 : x.len < y.len;
}

/* The protocol that names the member of the existential `exist`: signatures say the one that declared it first,
 * an existential the one that its own protocol sees. */
static const Dcl *naming_protocol(SymM *m, const Ty *exist, const GenReq *r) {
    SymKey key = sym_key(exist, r->subject->as.assoc.assoc, 0, SYM_N_PRIMARY);
    const Dcl *known = (const Dcl *)(const void *)sym_known(m->cx, key);
    if (known) return known;
    const Ty *subject = ty_exist_subject(m->cx, exist, r);
    known = subject ? dcl_nominal(m->cx, subject->as.assoc.assoc) : NULL;
    if (!known) m->bad = true;
    if (!m->bad) sym_keep(m->cx, key, (const char *)(const void *)known);
    return known;
}

/* `by`: the protocol to name it by, NULL for the one that it is declared in. */
static void put_assoc_name(SymM *m, const Ty *t, const Dcl *by) {
    const Dcl *assoc = t->as.assoc.assoc;
    sym_put_source_ident(m, assoc->name);
    if (needs_protocol(m, t->as.assoc.base)) {
        const Dcl *proto = by ? by : dcl_nominal(m->cx, assoc);
        if (proto) sym_put_nominal(m, proto);
        else m->bad = true;
    }
}

/* Writes the names of T.A.B and gives T; *deep: more than one name. NULL: it does not start at a parameter. */
static const Ty *put_assoc_path(SymM *m, const Ty *t, const Dcl *by, bool *deep) {
    const Ty *root = root_param(t);
    if (!root) return NULL;
    uint32_t n = 0;
    for (const Ty *p = t; p != root; p = p->as.assoc.base) n++;
    const Ty **path = ONE_NEW_N(m->cx->scratch, const Ty *, n);
    uint32_t at = n;
    for (const Ty *p = t; p != root; p = p->as.assoc.base) path[--at] = p;
    *deep = n > 1u;
    for (uint32_t i = 0; i < n; i++) {
        put_assoc_name(m, path[i], by);
        if (*deep && i == 0) put_char(m, '_');
    }
    return root;
}

/* ---- Requirements ---- */

static void put_type(SymM *m, const Ty *t);

/* `of`: the existential `any P<...>` whose Self the parameter is, or NULL. */
static void put_req_subject(SymM *m, const GenReq *r, const char *const letters[4], const char *extra, const Ty *of) {
    const Ty *t = r->subject;
    const Dcl *by = of && t->kind == TY_ASSOC ? naming_protocol(m, of, r) : NULL;
    m->is_box_self = of != NULL;
    SymKey key = type_key(m, t);
    /* the same name with another protocol is another type, but only where the protocol is written */
    if (by && by != dcl_nominal(m->cx, t->as.assoc.assoc) && needs_protocol(m, t->as.assoc.base)) key.b = by;
    if (t->kind == TY_ASSOC && try_sub(m, key)) {
        m->is_box_self = false;
        sym_put(m, letters[3]);
        sym_put(m, extra);
        return;
    }
    bool deep = false, assoc = t->kind == TY_ASSOC;
    const Ty *root = put_assoc_path(m, t, by, &deep);
    m->is_box_self = false;
    if (!root) {
        m->bad = true;
        return;
    }
    if (assoc) add_sub(m, key);
    sym_put(m, letters[deep ? 2 : assoc ? 1 : 0]);
    sym_put(m, extra);
    if (of) put_char(m, 's');
    else put_param_place(m, root);
}

static uint32_t inverse_number(const Dcl *proto) { return sv_eq_cstr(proto->name, "Copyable") ? 0u : 1u; }

static void put_requirement(SymM *m, const GenReq *r, const Ty *of) {
    static const char *const kConforms[4] = {"R", "Rp", "RP", "RQ"}, *const kSame[4] = {"Rs", "Rt", "RT", "RS"},
                      *const kSuper[4] = {"Rb", "Rc", "RC", "RB"}, *const kLayout[4] = {"Rl", "Rm", "RM", "RL"},
                      *const kInverse[4] = {"Ri", "Rj", "RJ", "RI"}, *const kShape[4] = {"Rh", "", "", ""};
    switch (r->kind) {
    case GEN_CONFORMS:
        sym_put_protocol(m, r->proto);
        put_req_subject(m, r, kConforms, "", of);
        break;
    case GEN_SAME_TYPE:
        put_type(m, r->type);
        put_req_subject(m, r, kSame, "", of);
        break;
    case GEN_SUPERCLASS:
        put_type(m, r->type);
        put_req_subject(m, r, kSuper, "", of);
        break;
    case GEN_SAME_SHAPE:
        if (r->subject->kind != TY_PARAM) m->bad = true;
        put_type(m, r->type);
        put_req_subject(m, r, kShape, "", of);
        break;
    case GEN_ANY_OBJECT:
        put_req_subject(m, r, kLayout, "", of);
        put_char(m, 'C');
        break;
    case GEN_INVERSE:
        put_req_subject(m, r, kInverse, inverse_number(r->proto) ? "0_" : "_", of);
        break;
    }
}

static bool any_inverse(const GenSig *sig, uint32_t from_depth) {
    for (uint32_t i = first_param(sig, from_depth); i < sig->param_count; i++)
        if (has_inverse(&sig->params[i])) return true;
    return false;
}

static void put_param_kinds(SymM *m, const SigParts *s) {
    for (uint32_t i = first_param(s->sig, s->first_depth); i < s->sig->param_count; i++) {
        uint32_t depth, index;
        param_place(s->sig, i, &depth, &index);
        if (s->sig->params[i].is_pack) {
            sym_put(m, "Rv");
            put_place(m, depth, index);
        }
        if (s->sig->params[i].is_value) {
            put_letters(m, "i", true);      /* only Int is allowed */
            sym_put(m, "RV");
            put_place(m, depth, index);
        }
    }
}

static void put_inverses(SymM *m, const SigParts *s) {
    for (uint32_t i = first_param(s->sig, s->inverse_depth); i < s->sig->param_count; i++) {
        uint32_t depth, index;
        param_place(s->sig, i, &depth, &index);
        for (uint32_t k = 0; k < 2u; k++) {
            if (!(k ? s->sig->params[i].not_escapable : s->sig->params[i].not_copyable)) continue;
            sym_put(m, "Ri");
            sym_put_index(m, k);
            put_place(m, depth, index);
        }
    }
}

static void put_param_counts(SymM *m, const SigParts *s) {
    const GenSig *sig = s->sig;
    if (sig->depth_count != s->first_depth + 1u || sig->depth_counts[s->first_depth] != 1u) {
        put_char(m, 'r');
        for (uint32_t d = s->first_depth; d < sig->depth_count; d++) {
            if (sig->depth_counts[d]) sym_put_index(m, sig->depth_counts[d] - 1u);
            else put_char(m, 'z');
        }
    }
    put_char(m, 'l');
}

/* False: the signature adds nothing, and nothing was written. */
static bool put_sig_parts(SymM *m, SigParts s) {
    const GenSig *sig = s.sig;
    if (!sig) return false;
    s.any_inverse = any_inverse(sig, s.inverse_depth);
    if (sig == s.outer && !s.any_inverse) return false;
    uint32_t count = 0;
    const GenReq **reqs = ONE_NEW_N(m->cx->scratch, const GenReq *, sig->req_count + 1u);
    for (uint32_t i = 0; i < sig->req_count; i++)
        if (!holds_in(m, &sig->reqs[i], s.outer)) reqs[count++] = &sig->reqs[i];
    if (!count && !s.any_inverse && s.outer && sig->depth_count <= s.first_depth) return false;
    /* One parameter around, about which nothing is said: the whole signature is shorter than the difference. */
    if (s.outer && sig->param_count == 1u && !s.outer->req_count && !s.any_inverse) s.first_depth = 0;
    const GenSig *before = m->sig;
    m->sig = sig;
    put_param_kinds(m, &s);
    for (uint32_t i = 0; i < count; i++) put_requirement(m, reqs[i], NULL);
    put_inverses(m, &s);
    put_param_counts(m, &s);
    m->sig = before;
    return true;
}

const GenSig *sym_sig_before_concurrency(SymM *m, const GenSig *sig) {
    if (!sig) return NULL;
    GenReq *reqs = ONE_NEW_N(m->cx->scratch, GenReq, sig->req_count + 1u);
    uint32_t count = 0;
    for (uint32_t i = 0; i < sig->req_count; i++)
        if (sig->reqs[i].kind != GEN_CONFORMS || !dcl_is_known(m->cx, sig->reqs[i].proto, DCL_K_SENDABLE))
            reqs[count++] = sig->reqs[i];
    if (count == sig->req_count) return sig;
    const GenSig *bare = ty_sig(m->cx, sig->depth_counts, sig->depth_count, sig->params, reqs, count);
    if (!bare) m->bad = true;
    return bare;
}

bool sym_put_sig_from(SymM *m, const GenSig *sig, const GenSig *outer, uint32_t inverse_depth) {
    uint32_t depth = outer ? outer->depth_count : 0u;
    return put_sig_parts(m, (SigParts){sig, outer, depth, m->no_inverse ? UINT32_MAX : inverse_depth, false});
}

bool sym_put_sig(SymM *m, const GenSig *sig, const GenSig *outer) {
    return sym_put_sig_from(m, sig, outer, outer ? outer->depth_count : 0u);
}

/* ---- Extensions and types as contexts ---- */

static bool sig_of(SymM *m, const Dcl *d, const GenSig **out) {
    *out = NULL;
    if (dcl_sig(m->cx, d, out)) return true;
    m->bad = true;
    return false;
}

const Dcl *sym_extension_around(const Dcl *type) {
    while (type && is_named(type)) type = type->parent;
    return type && type->kind == DCL_EXTENSION ? type : NULL;
}

/* An extension is at home with its type if both are in one module, each of them in the one that it moved from. */
bool sym_is_at_home(const OneCx *cx, const Dcl *ext, const Dcl *type) {
    const StrView a = old_module(cx, ext), b = old_module(cx, type);
    if (!a.len && !b.len) return dcl_module_of(ext) == dcl_module_of(type);
    return sv_eq(a.len ? a : dcl_module_of(ext)->name, b.len ? b : dcl_module_of(type)->name);
}

/* An extension is mentioned if it is not at home there, demands more, or extends a protocol. The own type
 * of an entity is mentioned like an extension of itself if parameters need not be copyable, except where an extension
 * further out has said so. A protocol does not say it of its Self. */
static const GenSig *sig_with_member_inverses(SymM *m, const GenSig *sig, const Dcl *member) {
    if (!sig || !member) return sig;
    if (member->kind != DCL_FUNC && member->kind != DCL_INIT && member->kind != DCL_SUBSCRIPT &&
        member->kind != DCL_VAR && member->kind != DCL_DEINIT) return sig;
    const GenSig *msig = NULL;
    if (!dcl_sig(m->cx, member, &msig) || !msig) return sig;
    if (msig->depth_count < sig->depth_count || msig->param_count < sig->param_count) return sig;
    for (uint32_t d = 0; d < sig->depth_count; d++)
        if (msig->depth_counts[d] != sig->depth_counts[d]) return sig;
    bool changed = false;
    for (uint32_t i = 0; i < sig->param_count && !changed; i++)
        changed = (sig->params[i].not_copyable && !msig->params[i].not_copyable) ||
                  (sig->params[i].not_escapable && !msig->params[i].not_escapable);
    if (!changed) return sig;
    GenSig *copy = ONE_NEW(m->cx->scratch, GenSig);
    *copy = *sig;
    GenParam *params = ONE_NEW_N(m->cx->scratch, GenParam, sig->param_count + 1u);
    for (uint32_t i = 0; i < sig->param_count; i++) {
        params[i] = sig->params[i];
        params[i].not_copyable &= msig->params[i].not_copyable;
        params[i].not_escapable &= msig->params[i].not_escapable;
    }
    copy->params = params;
    return copy;
}

static void put_type_context_for(SymM *m, const Dcl *p, const Dcl *member, bool innermost) {
    const Dcl *type = p->kind == DCL_EXTENSION ? dcl_nominal(m->cx, p) : p;
    const GenSig *sig, *type_sig;
    if (!type || !sig_of(m, p, &sig) || !sig_of(m, type, &type_sig)) {
        m->bad = true;
        return;
    }
    bool is_ext = p->kind == DCL_EXTENSION;
    /* Members of a `~Copyable` protocol do not say so, those of its extensions do. */
    bool says_inverses = is_ext || (innermost && type->kind != DCL_PROTOCOL && !sym_extension_around(type));
    put_nominal_in(m, type, is_ext);
    const GenSig *ctx_sig = says_inverses && member ? sig_with_member_inverses(m, sig, member) : sig;
    SigParts s = {ctx_sig, type_sig, type_sig ? type_sig->depth_count : 0u,
                  says_inverses && !m->no_inverse ? 0u : UINT32_MAX, false};
    bool ext = is_ext &&
               (type->kind == DCL_PROTOCOL || dcl_foreign(m->cx, type) || !sym_is_at_home(m->cx, p, type));
    bool more = sig && sig != type_sig;
    if (more) {
        more = false;
        for (uint32_t i = 0; i < sig->req_count && !more; i++) more = !holds_in(m, &sig->reqs[i], type_sig);
    }
    if (!ext && !more && !(ctx_sig && any_inverse(ctx_sig, s.inverse_depth))) return;
    sym_put_module_of(m, p);
    put_sig_parts(m, s);
    put_char(m, 'E');
}

static void put_type_context(SymM *m, const Dcl *p, bool innermost) { put_type_context_for(m, p, NULL, innermost); }

void sym_put_member_context(SymM *m, const Dcl *type_or_ext, const Dcl *member) {
    put_type_context_for(m, type_or_ext, member, true);
}

void sym_put_type_context(SymM *m, const Dcl *type_or_ext) { put_type_context_for(m, type_or_ext, NULL, true); }

/* ---- Types ---- */

static void put_elem_type(SymM *m, const Ty *t, bool autoclosure);

static bool is_unit(const Ty *t) { return t->kind == TY_TUPLE && !t->as.tuple.count; }

/* A type that says `sending` gives the value away as well. A closure whose parameters say nothing does not say that. */
static void put_param(SymM *m, const TyParam *p, bool literal, bool of_closure) {
    put_elem_type(m, p->type, p->autoclosure);
    TyOwn own = p->sending && p->own == TY_OWN_DEFAULT && !of_closure ? TY_OWN_CONSUMING : p->own;
    if (own == TY_OWN_INOUT) put_char(m, 'z');
    if (own == TY_OWN_SHARED) put_char(m, 'h');      /* `borrowing` is not said */
    if (own == TY_OWN_CONSUMING) put_char(m, 'n');
    if (p->isolated) sym_put(m, "Yi");
    if (p->sending) sym_put(m, "Yu");
    if (literal) sym_put(m, "Yt");
    if (p->variadic) put_char(m, 'd');
}

void sym_put_func(SymM *m, const TyFunc *f, bool is_list) {
    const bool *literal = m->literal, of_closure = m->of_closure;
    m->literal = NULL;
    m->of_closure = false;
    if (is_unit(f->result)) put_char(m, 'y');
    else put_type(m, f->result);
    if (!f->param_count) {
        put_char(m, 'y');
    } else if (f->param_count == 1u && !is_list && !f->params[0].variadic && f->params[0].type->kind != TY_TUPLE) {
        put_param(m, &f->params[0], literal && literal[0], of_closure);
    } else {
        for (uint32_t i = 0; i < f->param_count; i++) {
            put_param(m, &f->params[i], literal && literal[i], of_closure);
            if (!i) put_char(m, '_');
        }
        put_char(m, 't');
    }
    if (f->async) sym_put(m, "Ya");
    if (f->sendable) sym_put(m, "Yb");
    if (f->thrown) {
        const Ty *t = f->thrown;
        bool any_error = t->kind == TY_EXIST && t->as.exist.proto_count == 1u && !t->as.exist.superclass &&
                         dcl_is_known(m->cx, t->as.exist.protos[0], DCL_K_ERROR);
        if (!any_error) {
            put_type(m, t);
            put_char(m, 'Y');
        }
        put_char(m, 'K');
    }
    switch (f->iso) {
    case TY_ISO_NONE:
    case TY_ISO_PARAM: break;
    case TY_ISO_CALLER: sym_put(m, "YC"); break;
    case TY_ISO_ERASED: sym_put(m, "YA"); break;
    case TY_ISO_GLOBAL_ACTOR:
        put_type(m, f->global_actor);
        sym_put(m, "Yc");
        break;
    }
    if (f->sending_result) sym_put(m, "YT");
}

static void put_func_type(SymM *m, const TyFunc *f, bool autoclosure) {
    sym_put_func(m, f, false);
    switch (f->rep) {
    case TY_REP_THICK:
        if (autoclosure) sym_put(m, f->escaping ? "XA" : "XK");
        else sym_put(m, f->escaping ? "c" : "XE");
        break;
    case TY_REP_THIN: sym_put(m, "Xf"); break;
    case TY_REP_C: sym_put(m, "XC"); break;
    case TY_REP_BLOCK: sym_put(m, "XB"); break;
    }
}

static void put_elem_type(SymM *m, const Ty *t, bool autoclosure) {
    if (t->kind == TY_FUNC) put_func_type(m, &t->as.func, autoclosure);
    else put_type(m, t);
}

static void put_layout(SymM *m, const Ty *t) {
    bool first = true, dropped_class = false;
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        sym_put_protocol(m, t->as.exist.protos[i]);
        if (first) put_char(m, '_');
        first = false;
    }
    if (first) put_char(m, 'y');
    if (t->as.exist.superclass) {
        put_type(m, t->as.exist.superclass);
        sym_put(m, "Xc");
        return;
    }
    /* AnyObject that a protocol implies is not said */
    if (t->as.exist.any_object) {
        dropped_class = true;
        for (uint32_t i = 0; i < t->as.exist.proto_count; i++)
            if (t->as.exist.protos[i]->flags & DCL_F_CLASS_BOUND) dropped_class = false;
    }
    sym_put(m, dropped_class ? "Xl" : "p");
}

/* Requirements of the existential's own Self, `s`. A list has its mark behind the first one. */
static void put_loose(SymM *m, uint32_t inverses) {
    const bool both = inverses == (TY_NOT_COPYABLE | TY_NOT_ESCAPABLE);
    sym_put(m, both ? "Ri_s_Ri0_s" : inverses & TY_NOT_COPYABLE ? "Ri_s_" : "Ri0_s_");
}

static void put_existential(SymM *m, const Ty *t) {
    put_layout(m, t);
    const uint32_t inverses = m->no_inverse ? 0u : t->as.exist.inverses;
    if (inverses) put_loose(m, inverses);
    else if (!t->as.exist.req_count) return;
    for (uint32_t i = 0; i < t->as.exist.req_count; i++) {
        put_requirement(m, &t->as.exist.reqs[i], t);
        if (!i) put_char(m, '_');
    }
    sym_put(m, "XP");
}

/* Generic arguments, one list for every type, function and subscript around that could have parameters. */
typedef struct ArgLists { const Ty *const *args; uint32_t used, count; bool any; const GenSig *sig; } ArgLists;

static void put_expansion(SymM *m, const Ty *pattern);

/* A pack parameter given for a pack stands for all its elements, `repeat each T`; elsewhere it is one of them. */
static void put_arg(SymM *m, const Ty *t, bool for_pack) {
    if (!for_pack || t->kind != TY_PARAM || !t->as.param.is_pack) {
        put_type(m, t);
        return;
    }
    put_expansion(m, t);
    sym_put(m, "_QP");
}

static void put_arg_list(SymM *m, ArgLists *a, uint32_t count) {
    put_char(m, a->any ? '_' : 'y');
    a->any = true;
    if (count > a->count - a->used) m->bad = true;
    for (uint32_t i = 0; i < count && !m->bad; i++, a->used++)
        put_arg(m, a->args[a->used], a->sig && a->used < a->sig->param_count && a->sig->params[a->used].is_pack);
}

/* Parameters that `d` itself declares. */
static uint32_t own_params(SymM *m, const Dcl *d, const Dcl *around) {
    const GenSig *sig, *outer = NULL;
    if (!sig_of(m, d, &sig) || !sig) return 0;
    if (around && around->kind != DCL_MODULE && !sig_of(m, around, &outer)) return 0;
    return sig->param_count - (outer ? outer->param_count : 0u);
}

static void put_arg_lists(SymM *m, ArgLists *a, const Dcl *d) {
    const bool in_code = d && dcl_is_type(d) && dcl_is_in_code(d);      /* code that declares types has no parameters */
    if (d && d->kind == DCL_EXTENSION) d = dcl_nominal(m->cx, d);
    if (d && d->kind == DCL_ACCESSOR) d = d->parent;
    if (!d || d->kind == DCL_MODULE) return;
    const Dcl *around = in_code ? NULL : d->parent;
    if (around && around->kind == DCL_EXTENSION) around = dcl_nominal(m->cx, around);
    put_arg_lists(m, a, around);
    if (d->kind != DCL_VAR && d->kind != DCL_PARAM) put_arg_list(m, a, own_params(m, d, around));
}

/* What a conditional conformance asks of the arguments and the type itself does not. `conf` NULL: that an argument is
 * copyable or may escape, for which there is no Conf. */
typedef struct Condition { const Ty *type; const Dcl *proto; const Conf *conf; } Condition;
typedef struct Conditions { ONE_VEC(Condition) v; } Conditions;

/* Whether a parameter that has these requirements is copyable (`k` 0) or may escape (1) without saying so. */
static bool follows_from_reqs(SymM *m, const GenSig *sig, const Ty *param, uint32_t k) {
    for (uint32_t i = 0; i < sig->req_count; i++) {
        const GenReq *r = &sig->reqs[i];
        if (r->subject != param) continue;
        if (r->kind == GEN_SUPERCLASS || r->kind == GEN_SAME_TYPE) return true;
        if (r->kind != GEN_CONFORMS || is_marker(r->proto)) continue;
        const GenSig *self = ty_req_sig(m->cx, r->proto);
        if (!self) m->bad = true;
        else if (!(k ? self->params[0].not_escapable : self->params[0].not_copyable)) return true;
    }
    return false;
}

/* What stands before `r` in the signature and is not in GenSig.reqs: parameters that need not be copyable for the type
 * and have to be for the conformance. `next` counts them, two for each parameter. */
static uint32_t copyable_before(SymM *m, const DclConf *stated, const GenSig *type_sig, const Ty *const *types,
                                const GenReq *r, uint32_t next, Conditions *out) {
    const GenSig *sig = stated->sig;
    const Ty *stop = r && r->subject->kind == TY_PARAM ? r->subject : NULL;
    uint32_t end = stop ? first_param(sig, stop->as.param.depth) + stop->as.param.index : sig->param_count;
    for (; next < 2u * sig->param_count; next++) {
        uint32_t i = next / 2u, k = next % 2u, depth, index;
        const Dcl *proto = dcl_known(m->cx, k ? DCL_K_ESCAPABLE : DCL_K_COPYABLE);
        if (i > end || (i == end && (!proto || !sorts_before(proto, r->proto)))) break;
        const GenParam *was = &type_sig->params[i], *is = &sig->params[i];
        if (k ? !was->not_escapable || is->not_escapable : !was->not_copyable || is->not_copyable) continue;
        param_place(sig, i, &depth, &index);
        if (follows_from_reqs(m, sig, ty_param(m->cx, depth, index, is->is_pack), k)) continue;
        if (!proto) m->bad = true;
        *ONE_PUSH(m->cx->scratch, &out->v) = (Condition){types[i], proto, NULL};
    }
    return next;
}

/* In the order of the signature. `confs` NULL: the conformance can only depend on what is copyable. */
static void list_conditions(SymM *m, const DclConf *stated, const Ty *const *types, const Conf *const *confs,
                            Conditions *out) {
    const GenSig *sig = stated->sig, *type_sig;
    if (!stated->conditional || !sig || !sig_of(m, stated->type, &type_sig)) return;
    if (!type_sig || type_sig->param_count != sig->param_count) {
        m->bad = true;
        return;
    }
    uint32_t conf = 0, next = 0;
    for (uint32_t i = 0; i < sig->req_count; i++) {
        const GenReq *r = &sig->reqs[i];
        if (r->kind != GEN_CONFORMS) continue;
        const Conf *arg = confs ? confs[conf] : NULL;
        conf++;
        if (is_marker(r->proto) || holds_in(m, r, type_sig)) continue;
        if (!arg) m->bad = true;
        next = copyable_before(m, stated, type_sig, types, r, next, out);
        *ONE_PUSH(m->cx->scratch, &out->v) = (Condition){arg ? arg->type : NULL, r->proto, arg};
    }
    copyable_before(m, stated, type_sig, types, NULL, next, out);
}

/* The conformance as it is stated: that of a superclass for a class that inherits it. */
static const Conf *stated_conf(const Conf *c) {
    while (c && c->kind == CONF_INHERITED) c = c->base;
    return c && c->kind == CONF_CONCRETE && c->stated ? c : NULL;
}

/* Whether the conformance, or one that it depends on, is stated in a module that has neither the type nor the
 * protocol: then the name has to say which one it is. Objective-C knows only one for each class and protocol. */
static bool is_retroactive(SymM *m, const Conf *c) {
    if (!c) return false;
    if (c->kind == CONF_PACK) {
        for (uint32_t i = 0; i < c->elem_count; i++)
            if (is_retroactive(m, c->elems[i])) return true;
        return false;
    }
    const Conf *s = stated_conf(c);
    if (!s || s->proto->flags & DCL_F_OBJC) return false;
    const Dcl *where = dcl_module_of(s->stated->where);
    if (where != dcl_module_of(s->stated->type) && where != dcl_module_of(s->stated->proto)) return true;
    if (!s->stated->conditional || !s->subs) return false;
    SymKey key = sym_key(s, NULL, 0, SYM_N_RETROACTIVE);
    const char *known = sym_known(m->cx, key);
    if (known) return known[0] == 'y';
    Conditions all = {0};
    list_conditions(m, s->stated, s->subs->types, s->subs->confs, &all);
    bool found = false;
    for (uint32_t i = 0; i < all.v.count && !found; i++) found = is_retroactive(m, all.v.items[i].conf);
    if (!m->bad) sym_keep(m->cx, key, found ? "yes" : "no");
    return found;
}

static void put_conf_use(SymM *m, const Conf *c);
static void put_conditions(SymM *m, const DclConf *stated, const Ty *const *types, const Conf *const *confs);

/* That `t` is copyable, or may escape. A type parameter says nothing, and existentials all share the conformance of
 * `Any`. The stock compiler fails for tuples. */
static void put_copyable_use(SymM *m, const Ty *t, const Dcl *proto) {
    const DclConf *stated = NULL;
    switch (t->kind) {
    case TY_PARAM:
    case TY_ASSOC: return;
    case TY_EXIST: put_type(m, ty_exist(m->cx, NULL, 0, NULL, false, NULL, 0)); break;
    case TY_NOMINAL:
        if (!dcl_find_conformance(m->cx, t->as.nominal.decl, proto, &stated)) m->bad = true;
        put_type(m, t);
        break;
    case TY_FUNC:
    case TY_METATYPE:
    case TY_EXIST_META: put_type(m, t); break;
    default: m->bad = true; return;
    }
    sym_put_protocol(m, proto);
    sym_put(m, "HP");
    if (stated) put_conditions(m, stated, t->as.nominal.args, NULL);
    else put_char(m, 'y');
    sym_put(m, "HC");
}

static void put_conditions(SymM *m, const DclConf *stated, const Ty *const *types, const Conf *const *confs) {
    Conditions all = {0};
    list_conditions(m, stated, types, confs, &all);
    for (uint32_t i = 0; i < all.v.count && !m->bad; i++) {
        const Condition *c = &all.v.items[i];
        if (c->conf) put_conf_use(m, c->conf);
        else put_copyable_use(m, c->type, c->proto);
        if (!i) put_char(m, '_');
    }
    if (!all.v.count) put_char(m, 'y');
}

/* What a type parameter conforms to: the number of the requirement that says it, after two that are reserved. Where only
 * another requirement implies it, the way there would have to be written: not known. */
static void put_required_conf(SymM *m, const Conf *c) {
    uint32_t number = 0, i = 0;
    for (; m->sig && i < m->sig->req_count; i++) {
        const GenReq *r = &m->sig->reqs[i];
        if (r->kind != GEN_CONFORMS) continue;
        if (r->subject == c->type && r->proto == c->proto) break;
        number++;
    }
    if (!m->sig || i == m->sig->req_count) {
        m->bad = true;
        return;
    }
    put_type(m, c->type);
    sym_put_protocol(m, c->proto);
    sym_put(m, "HD");
    sym_put_index(m, number + 2u);
}

static void put_conf_use(SymM *m, const Conf *c) {
    if (c && c->kind == CONF_ABSTRACT) {
        put_required_conf(m, c);
        return;
    }
    if (c && c->kind == CONF_PACK) {
        for (uint32_t i = 0; i < c->elem_count; i++) {
            put_conf_use(m, c->elems[i]);
            if (!i) put_char(m, '_');
        }
        if (!c->elem_count) put_char(m, 'y');
        sym_put(m, "HX");
        return;
    }
    const Conf *s = stated_conf(c);
    if (!s && !(c && c->kind == CONF_SELF)) {
        m->bad = true;
        return;
    }
    put_type(m, c->type);
    sym_put_protocol(m, c->proto);
    const Dcl *where = s ? dcl_module_of(s->stated->where) : NULL;
    if (!s || s->proto->flags & DCL_F_OBJC || where == dcl_module_of(s->stated->type)) sym_put(m, "HP");
    else if (where == dcl_module_of(s->stated->proto)) sym_put(m, "Hp");
    else sym_put_module(m, where);
    if (s && s->subs) put_conditions(m, s->stated, s->subs->types, s->subs->confs);
    else put_char(m, 'y');
    sym_put(m, "HC");
}

static void put_retroactive(SymM *m, const Substs *subs) {
    if (!subs) return;
    uint32_t number = 0, conf = 0;
    for (uint32_t i = 0; i < subs->sig->req_count; i++) {
        if (subs->sig->reqs[i].kind != GEN_CONFORMS) continue;
        const Conf *c = subs->confs[conf++];
        if (is_marker(subs->sig->reqs[i].proto)) continue;
        if (!c) m->bad = true;
        if (is_retroactive(m, c)) {
            put_conf_use(m, c);
            put_char(m, 'g');
            sym_put_index(m, number);
        }
        number++;
    }
}

static void put_bound(SymM *m, const Ty *t) {
    const Dcl *d = t->as.nominal.decl;
    if (!t->as.nominal.arg_count) {
        sym_put_nominal(m, d);
        return;
    }
    if (try_sub(m, type_key(m, t))) return;
    if (dcl_is_known(m->cx, d, DCL_K_OPTIONAL)) {
        put_type(m, t->as.nominal.args[0]);
        sym_put(m, "Sg");
    } else {
        sym_put_nominal(m, d);
        const GenSig *sig;
        ArgLists a = {t->as.nominal.args, 0, t->as.nominal.arg_count, false, sig_of(m, d, &sig) ? sig : NULL};
        put_arg_lists(m, &a, d);
        if (a.used != a.count) m->bad = true;
        if (a.sig && a.sig->conf_count) {
            const Substs *subs = ty_nominal_substs(m->cx, t, m->sig ? m->sig : m->facts);
            if (!subs) m->bad = true;
            put_retroactive(m, subs);
        }
        put_char(m, 'G');
    }
    add_sub(m, type_key(m, t));
}

static void put_opaque(SymM *m, const Ty *t) {
    const Dcl *owner = sym_storage_of(t->as.opaque.owner);
    if (owner == m->owner) {
        if (!t->as.opaque.index) {
            sym_put(m, "Qr");
        } else {
            sym_put(m, "QR");
            sym_put_index(m, t->as.opaque.index - 1u);
        }
        return;
    }
    if (try_sub(m, type_key(m, t))) return;
    const GenSig *before = m->sig;
    sym_put_entity(m, owner, TL_ENTRY_SELF);
    m->sig = before;
    sym_put(m, "QO");
    const Substs *subs = t->as.opaque.subs;
    ArgLists a = {subs ? subs->types : NULL, 0, subs ? subs->sig->param_count : 0u, false, subs ? subs->sig : NULL};
    put_arg_lists(m, &a, owner);
    if (owner->kind == DCL_VAR) put_arg_list(m, &a, 0);
    if (a.used != a.count) m->bad = true;
    put_retroactive(m, subs);
    sym_put(m, "Qo");
    sym_put_index(m, t->as.opaque.index);
    add_sub(m, type_key(m, t));
}

static void put_member_type(SymM *m, const Ty *t) {
    const Ty *base = t->as.assoc.base;
    if (root_param(t)) {
        if (try_sub(m, type_key(m, t))) return;
        bool deep;
        const Ty *root = put_assoc_path(m, t, NULL, &deep);
        if (!root->as.param.depth && !root->as.param.index) {
            sym_put(m, deep ? "QZ" : "Qz");
        } else {
            sym_put(m, deep ? "QY" : "Qy");
            put_param_place(m, root);
        }
    } else {
        while (base->kind == TY_ASSOC) base = base->as.assoc.base;
        if (base->kind != TY_OPAQUE) {
            m->bad = true;
            return;
        }
        if (try_sub(m, type_key(m, t))) return;
        put_type(m, t->as.assoc.base);
        put_assoc_name(m, t, NULL);
        sym_put(m, "Qx");
    }
    add_sub(m, type_key(m, t));
}

/* The first parameter pack in a pattern; its length is that of the expansion. */
static const Ty *find_pack(const Ty *t) {
    if (!(t->flags & TY_HAS_PACK)) return NULL;
    const Ty *found = NULL;
    switch (t->kind) {
    case TY_PARAM: return t->as.param.is_pack ? t : NULL;
    case TY_ASSOC: return find_pack(t->as.assoc.base);
    case TY_NOMINAL:
        for (uint32_t i = 0; i < t->as.nominal.arg_count && !found; i++) found = find_pack(t->as.nominal.args[i]);
        return found;
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count && !found; i++) found = find_pack(t->as.tuple.elems[i].type);
        return found;
    case TY_FUNC:
        for (uint32_t i = 0; i < t->as.func.param_count && !found; i++) found = find_pack(t->as.func.params[i].type);
        return found ? found : find_pack(t->as.func.result);
    case TY_METATYPE: return find_pack(t->as.inner);
    default: return NULL;
    }
}

static bool before(const Ty *a, const Ty *b) {
    return a->as.param.depth != b->as.param.depth ? a->as.param.depth < b->as.param.depth
                                                  : a->as.param.index < b->as.param.index;
}

/* The first parameter that has as many elements as `pack`: the signature says so, or it makes members of both the same. */
static const Ty *first_of_shape(SymM *m, const Ty *pack) {
    ONE_VEC(const Ty *) same = {0};
    const Ty *first = pack;
    *ONE_PUSH(m->cx->scratch, &same) = pack;
    for (uint32_t i = 0; m->sig && i < same.count; i++) {
        if (before(same.items[i], first)) first = same.items[i];
        for (uint32_t k = 0; k < m->sig->req_count; k++) {
            const GenReq *r = &m->sig->reqs[k];
            if (r->kind != GEN_SAME_SHAPE && r->kind != GEN_SAME_TYPE) continue;
            const Ty *a = find_pack(r->subject), *b = find_pack(r->type);
            const Ty *other = a == same.items[i] ? b : b == same.items[i] ? a : NULL;
            bool known = !other;
            for (uint32_t n = 0; n < same.count; n++) known |= same.items[n] == other;
            if (!known) *ONE_PUSH(m->cx->scratch, &same) = other;
        }
    }
    return first;
}

static void put_expansion(SymM *m, const Ty *pattern) {
    const Ty *pack = find_pack(pattern);
    if (!pack) {
        m->bad = true;
        return;
    }
    put_type(m, pattern);
    put_type(m, first_of_shape(m, pack));
    sym_put(m, "Qp");
}

/* "Int64" is Bi64_, "Vec4xFPIEEE32" is Bf32_Bv4_. */
static void put_builtin(SymM *m, StrView name) {
    static const struct { const char *name, *letters; } kPlain[] = {
        {"RawPointer", "Bp"}, {"NativeObject", "Bo"}, {"BridgeObject", "Bb"}, {"UnknownObject", "BO"}, {"Word", "Bw"},
        {"UnsafeValueBuffer", "BB"}, {"IntLiteral", "BI"}, {"RawUnsafeContinuation", "Bc"}, {"Executor", "Be"},
        {"Job", "Bj"}, {"DefaultActorStorage", "BD"}, {"NonDefaultDistributedActorStorage", "Bd"}, {"SILToken", "Bt"},
        {"PackIndex", "BP"}, {"ImplicitActor", "BA"},
    };
    for (size_t i = 0; i < sizeof(kPlain) / sizeof(*kPlain); i++)
        if (sv_eq_cstr(name, kPlain[i].name)) {
            sym_put(m, kPlain[i].letters);
            return;
        }
    const char *lead = NULL;
    uint32_t skip = 0;
    if (sv_starts_with_cstr(name, "Int")) lead = "Bi", skip = 3;
    else if (sv_starts_with_cstr(name, "FPIEEE")) lead = "Bf", skip = 6;
    else if (sv_starts_with_cstr(name, "Vec")) skip = 3;
    uint32_t end = skip;
    while (end < name.len && is_digit(name.ptr[end])) end++;
    if (skip && end > skip && lead && end == name.len) {
        sym_put(m, lead);
        put_bytes(m, name.ptr + skip, end - skip);
        put_char(m, '_');
    } else if (skip && end > skip && !lead && end < name.len && name.ptr[end] == 'x') {
        put_builtin(m, sv_make(name.ptr + end + 1u, name.len - end - 1u));
        sym_put(m, "Bv");
        put_bytes(m, name.ptr + skip, end - skip);
        put_char(m, '_');
    } else {
        m->bad = true;
    }
}

static void put_tuple(SymM *m, const Ty *t) {
    if (!t->as.tuple.count) put_char(m, 'y');
    for (uint32_t i = 0; i < t->as.tuple.count; i++) {
        put_type(m, t->as.tuple.elems[i].type);
        if (t->as.tuple.elems[i].label.len) sym_put_source_ident(m, t->as.tuple.elems[i].label);
        if (!i) put_char(m, '_');
    }
    put_char(m, 't');
}

static void put_metatype(SymM *m, const Ty *t) {
    static const char *const kReps[] = {"", "t", "T", "o"};
    bool exist = t->kind == TY_EXIST_META;
    put_type(m, t->as.inner);
    if (t->meta == TY_META_NONE) sym_put(m, exist ? "Xp" : "m");
    else {
        sym_put(m, exist ? "Xm" : "XM");
        sym_put(m, kReps[t->meta]);
    }
}

static void put_type(SymM *m, const Ty *t) {
    if (m->bad || !t) {
        m->bad = true;
        return;
    }
    switch (t->kind) {
    case TY_BUILTIN: put_builtin(m, t->as.builtin); return;
    case TY_NOMINAL: put_bound(m, t); return;
    case TY_TUPLE: put_tuple(m, t); return;
    case TY_FUNC: put_func_type(m, &t->as.func, false); return;
    case TY_LFUNC: sym_put_lowered(m, t->as.lfunc, m->sig); return;
    case TY_METATYPE:
    case TY_EXIST_META: put_metatype(m, t); return;
    case TY_EXIST: put_existential(m, t); return;
    case TY_PARAM:
        if (!t->as.param.depth && !t->as.param.index) {
            put_char(m, 'x');
        } else {
            put_char(m, 'q');
            put_param_place(m, t);
        }
        return;
    case TY_ASSOC: put_member_type(m, t); return;
    case TY_OPAQUE: put_opaque(m, t); return;
    case TY_PACK:
        if (!t->as.pack.count) put_char(m, 'y');
        for (uint32_t i = 0; i < t->as.pack.count; i++) {
            put_type(m, t->as.pack.elems[i]);
            if (!i) put_char(m, '_');
        }
        sym_put(m, "QP");
        return;
    case TY_PACK_EXPANSION: put_expansion(m, t->as.inner); return;
    case TY_SELF:
        put_type(m, t->as.inner);
        sym_put(m, "XD");
        return;
    case TY_REF:
        put_type(m, t->as.ref.type);
        sym_put(m, t->as.ref.kind == TY_REF_WEAK ? "Xw" : t->as.ref.kind == TY_REF_UNOWNED ? "Xo" : "Xu");
        return;
    case TY_INTEGER: {
        int64_t v = t->as.integer;
        sym_put(m, v < 0 ? "$n" : "$");
        uint64_t n = v < 0 ? 0u - (uint64_t)v : (uint64_t)v;
        if (n) put_number(m, n - 1u);
        put_char(m, '_');
        return;
    }
    default: m->bad = true; return;     /* unknown, or a type that only exists inside one function */
    }
}

void sym_put_type(SymM *m, const Ty *t, const GenSig *sig) {
    const GenSig *before = m->sig;
    m->sig = sig;
    put_type(m, t);
    m->sig = before;
}

/* ---- Lowered function types, for the names of thunks ---- */

static char param_letter(IrConv c) {
    switch (c) {
    case IR_IN_OWNED: return 'x';
    case IR_IN_GUARANTEED: return 'g';
    case IR_IN_TRIVIAL: return 'y';
    case IR_INDIRECT_IN: return 'i';
    case IR_INDIRECT_IN_GUARANTEED: return 'n';
    case IR_INDIRECT_INOUT: return 'l';
    case IR_INDIRECT_ALIASABLE: return 'b';
    case IR_PACK_GUARANTEED: return 'p';
    case IR_PACK_OWNED: return 'v';
    case IR_PACK_INOUT: return 'm';
    default: return 0;
    }
}

static char result_letter(IrConv c) {
    switch (c) {
    case IR_OUT_OWNED: return 'o';
    case IR_OUT_TRIVIAL:
    case IR_OUT_UNOWNED: return 'd';
    case IR_OUT_AUTORELEASED: return 'a';
    case IR_OUT_INNER_POINTER: return 'u';
    case IR_OUT_GUARANTEED: return 'g';
    case IR_OUT_GUARANTEED_ADDRESS: return 'n';
    case IR_OUT_INOUT: return 'l';
    case IR_INDIRECT_OUT: return 'r';
    case IR_PACK_OUT: return 'k';
    default: return 0;
    }
}

static void put_slots(SymM *m, OneText *letters, const IrSlotTy *slots, uint32_t count, const char *lead, bool params) {
    for (uint32_t i = 0; i < count; i++) {
        char c = params ? param_letter(slots[i].conv) : result_letter(slots[i].conv);
        if (!c) m->bad = true;
        else one_text(letters, "%s%c", lead, c);
        if (params && slots[i].sending) one_text(letters, "T");
        if (params && slots[i].isolated) one_text(letters, "I");
        put_type(m, slots[i].ty);
    }
}

void sym_put_lowered(SymM *m, const IrSig *sig, const GenSig *outer) {
    OneText letters = {.arena = m->cx->scratch};
    const GenSig *before = m->sig;
    m->sig = sig->generics ? sig->generics : outer;
    one_text(&letters, "I%s%s%s", sig->pseudogeneric ? "P" : "", sig->noescape ? "" : "e", sig->erased_iso ? "A" : "");
    switch (sig->rep) {
    case IR_REP_THICK: one_text(&letters, "g"); break;
    case IR_REP_BLOCK: one_text(&letters, "yB"); break;
    case IR_REP_THIN: one_text(&letters, "t"); break;
    case IR_REP_C: one_text(&letters, "tC"); break;
    case IR_REP_METHOD: one_text(&letters, "tM"); break;
    case IR_REP_OBJC_METHOD: one_text(&letters, "tO"); break;
    case IR_REP_WITNESS: one_text(&letters, "tW"); break;
    default: m->bad = true; break;
    }
    static const char *const kCoro[] = {"", "A", "I"};
    one_text(&letters, "%s%s%s", kCoro[sig->coro], sig->sendable ? "h" : "", sig->async ? "H" : "");
    bool sends = false;
    for (uint32_t i = 0; i < sig->result_count; i++) sends |= sig->results[i].sending;
    if (sends) one_text(&letters, "T");
    put_slots(m, &letters, sig->params, sig->param_count, "", true);
    put_slots(m, &letters, sig->results, sig->result_count, "", false);
    put_slots(m, &letters, sig->yields, sig->yield_count, "Y", true);
    if (sig->error) {
        /* An error that comes back directly counts as owned, also where there is nothing to own. */
        IrSlotTy error = *sig->error;
        if (error.conv == IR_OUT_TRIVIAL) error.conv = IR_OUT_OWNED;
        put_slots(m, &letters, &error, 1, "z", false);
    }
    if (sig->generics) sym_put_sig(m, sig->generics, NULL);
    one_text(&letters, "_");
    sym_put(m, letters.items);
    m->sig = before;
}

/* ---- Conformances ---- */

bool sym_req_holds(SymM *m, const GenReq *r, const GenSig *outer) { return holds_in(m, r, outer); }

/* `applied`: the type with what the conditions make equal, as thunks have it. If that is another type, its conditions are
 * not mentioned any more. */
void sym_put_conformance(SymM *m, const DclConf *conf, bool applied) {
    const GenSig *type_sig;
    if (!sig_of(m, conf->type, &type_sig)) return;
    const Ty *declared = dcl_self_type(m->cx, conf->type);
    const Ty *type = applied && conf->sig ? ty_reduce(m->cx, declared, conf->sig) : declared;
    m->facts = conf->sig ? conf->sig : type_sig;
    sym_put_type(m, type, NULL);
    m->facts = NULL;

    sym_put_protocol(m, conf->proto);
    /* A conformance that importing a header makes belongs to no module. */
    if (conf->where == conf->type && dcl_foreign(m->cx, conf->type)) sym_put(m, dcl_foreign(m->cx, conf->proto) ? "So" : "SC");
    else sym_put_module_of(m, conf->where);
    if (type != declared) return;
    const bool silent = m->no_inverse || sym_has_attr(conf->where, "@_preInverseGenerics");
    SigParts s = {conf->sig, type_sig, type_sig ? type_sig->depth_count : 0u, silent ? UINT32_MAX : 0u, false};
    put_sig_parts(m, s);
}
