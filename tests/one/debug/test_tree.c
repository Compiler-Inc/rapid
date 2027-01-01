/* The tree of debugging entries in compiler/debug_info.c: what is written is what another reader finds, and what has no
 * meaning (a range outside of the code, a reference into another unit) is refused with the builder left as it was. */
#include "../../dwarf_read.h"
#include "../../../compiler/debug_info.h"

#include <unistd.h>

static unsigned checks, failures;
#define CHECK(expr) do { \
    ++checks; \
    if (!(expr)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); ++failures; } \
} while (0)

enum { TEXT_BYTES = 0x200, MANY = 5000 };

typedef struct Object { MeBuilder me; int text, data, symbol; } Object;

static void open_object(Object *o) {
    static const uint8_t zero[TEXT_BYTES];
    me_init(&o->me);
    o->text = me_sec(&o->me, "__TEXT", "__text", 2, S_ATTR_PURE_INSTRUCTIONS);
    me_emit(&o->me, o->text, zero, sizeof zero);
    o->data = me_sec(&o->me, "__DATA", "__data", 3, S_REGULAR);
    me_emit(&o->me, o->data, zero, 32);
    o->symbol = me_def(&o->me, "_a_global", o->data, 16, true, false, false);
}

static bool emit(Object *o, DebugEntry *root) {
    static const char *const files[] = {"a.swift", "b.swift"};
    static const DebugLine lines[] = {{.offset = 0x10, .line = 3, .column = 1}, {.offset = 0x20, .line = 4, .column = 5}};
    static const DebugFunction functions[] = {
        {.name = "f", .linkage_name = "$s1M1fyyF", .offset = 0x10, .size = 0x90, .line = 3, .lines = lines, .line_count = 2},
        {.name = "g", .offset = 0xa0, .size = 0x20, .line = 9},
    };
    const DebugUnit unit = {.directory = "/d", .files = files, .file_count = 2, .functions = functions, .function_count = 2, .root = root};
    return debug_info_emit(&o->me, o->text, &unit);
}

/* Written to a file and read back. */
static bool read_back(Object *o, DwFile *f) {
    char path[] = "/tmp/debug_tree.XXXXXX";
    const int fd = mkstemp(path);
    if (fd < 0) return false;
    close(fd);
    const bool ok = me_write_obj(&o->me, path, 14u << 16, 14u << 16) && dw_open(f, path);
    if (!ok) fprintf(stderr, "read back: %s\n", f->why);
    unlink(path);
    return ok;
}

static DebugAttribute number(uint16_t name, uint64_t n) { return (DebugAttribute){.name = name, .form = DEBUG_FORM_NUMBER, .as.number = n}; }
static DebugAttribute text(uint16_t name, const char *s) { return (DebugAttribute){.name = name, .form = DEBUG_FORM_STRING, .as.string = s}; }
static DebugAttribute to(const DebugEntry *e) { return (DebugAttribute){.name = 0x49, .form = DEBUG_FORM_ENTRY, .as.entry = e}; }
static DebugAttribute address(uint16_t name, uint64_t n) { return (DebugAttribute){.name = name, .form = DEBUG_FORM_ADDRESS, .as.number = n}; }

static const DwEntry *named(const DwFile *f, const char *name) {
    for (uint32_t i = 0; i < f->count; i++) if (f->entries[i].name && !strcmp(f->entries[i].name, name)) return &f->entries[i];
    return NULL;
}

static void round_trip(void) {
    static const uint8_t place[] = {0x91, 0x68};            /* fbreg -24 */
    static const DebugRange parts[] = {{0x20, 0x30}, {0x40, 0x44}, {0x80, 0xa0}};
    DebugEntry root = {.tag = 0x11}, function = {.tag = 0x2e}, block = {.tag = 0x0b}, variable = {.tag = 0x34},
               type = {.tag = 0x13}, constant = {.tag = 0x26}, global = {.tag = 0x34}, empty = {.tag = 0x0b};
    DebugAttribute of_function[] = {address(0x11, 0x10), number(0x12, 0x90), text(0x03, "f"), text(0x6e, "$s1M1fyyF"), to(&type)};
    DebugAttribute of_block[] = {{.name = 0x55, .form = DEBUG_FORM_RANGES, .length = 3, .as.ranges = parts}};
    DebugAttribute of_variable[] = {{.name = 0x02, .form = DEBUG_FORM_EXPRESSION, .length = 2, .as.bytes = place},
                                    text(0x03, "x"), number(0x3b, 300), to(&constant), {.name = 0x34, .form = DEBUG_FORM_FLAG}};
    DebugAttribute of_type[] = {text(0x03, "Int"), text(0x6e, "$sSiD"), number(0x0b, 8), number(0x3fe6, 0x1e)};
    DebugAttribute of_constant[] = {to(&type)};
    DebugAttribute of_global[] = {text(0x03, "a"), {.name = 0x02, .form = DEBUG_FORM_STORAGE}, {.name = 0x3f, .form = DEBUG_FORM_FLAG}};
#define ATTRIBUTES(e) e.attributes = of_##e, e.attribute_count = sizeof of_##e / sizeof *of_##e
    ATTRIBUTES(function); ATTRIBUTES(block); ATTRIBUTES(variable); ATTRIBUTES(type); ATTRIBUTES(constant); ATTRIBUTES(global);
    debug_entry_add(&root, &function);
    debug_entry_add(&function, &block);
    debug_entry_add(&block, &variable);
    debug_entry_add(&block, &empty);
    debug_entry_add(&root, &global);
    debug_entry_add(&root, &type);                          /* behind its uses */
    debug_entry_add(&root, &constant);

    Object o;
    open_object(&o);
    of_global[1].length = (uint32_t)o.symbol;
    CHECK(emit(&o, &root));
    DwFile f;
    CHECK(read_back(&o, &f));
    CHECK(f.count == 8);
    const DwEntry *x = named(&f, "x"), *fn = named(&f, "f"), *a = named(&f, "a");
    CHECK(x && fn && a);
    if (x && fn && a) {
        CHECK(x->tag == 0x34 && x->line == 300 && x->artificial && x->location.len == 2 && !memcmp(x->location.at, place, 2));
        CHECK(dw_type_name(&f, x->type) && !strcmp(dw_type_name(&f, x->type), "$sSiD"));
        const DwEntry *b = &f.entries[x->parent];
        CHECK(b->tag == 0x0b && b->range_count == 3 && b->ranges[1].start == 0x40 && b->ranges[1].end == 0x44 && b->ranges[2].end == 0xa0);
        CHECK(&f.entries[b->parent] == fn && fn->range_count == 1 && fn->ranges[0].start == 0x10 && fn->ranges[0].end == 0xa0);
        CHECK(fn->type && fn->type == dw_find(&f, x->type)->type);
        CHECK(a->external && a->location.len == 9 && a->location.at[0] == 0x03 && a->parent == 0);
    }
    /* The place of the global is told by its symbol, everything else by its section. */
    bool found = false;
    for (int s = 0; s < o.me.nsecs; s++) {
        if (strcmp(o.me.secs[s].sectname, "__debug_info")) continue;
        for (size_t r = 0; r < o.me.secs[s].nrels; r++) {
            const struct relocation_info *rel = &o.me.secs[s].rels[r];
            if (rel->r_extern) found = !found && rel->r_length == 3;
            else CHECK((int)rel->r_symbolnum == o.text + 1);
        }
    }
    CHECK(found);
    dw_close(&f);
    me_free(&o.me);
}

/* Each is wrong in one place. The builder must have no more sections than before. */
static void refuse(DebugAttribute wrong, const char *what) {
    DebugEntry root = {.tag = 0x11}, child = {.tag = 0x0b, .attributes = &wrong, .attribute_count = 1};
    debug_entry_add(&root, &child);
    Object o;
    open_object(&o);
    const int before = o.me.nsecs;
    const bool ok = emit(&o, &root);
    if (ok || o.me.nsecs != before) fprintf(stderr, "accepted: %s\n", what);
    CHECK(!ok && o.me.nsecs == before);
    me_free(&o.me);
}

static void refusals(void) {
    static const DebugRange empty[] = {{0x10, 0x10}}, backwards[] = {{0x20, 0x30}, {0x28, 0x40}}, outside[] = {{0x10, TEXT_BYTES + 1}};
    static const uint8_t byte;
    DebugEntry elsewhere = {.tag = 0x13};
    refuse(text(0x03, NULL), "a string that is missing");
    refuse(to(NULL), "a reference to nothing");
    refuse(to(&elsewhere), "a reference to an entry of no unit");
    refuse(address(0x11, TEXT_BYTES), "an address behind the code");
    refuse((DebugAttribute){.name = 0x55, .form = DEBUG_FORM_RANGES, .length = 1, .as.ranges = empty}, "an empty range");
    refuse((DebugAttribute){.name = 0x55, .form = DEBUG_FORM_RANGES, .length = 2, .as.ranges = backwards}, "ranges that overlap");
    refuse((DebugAttribute){.name = 0x55, .form = DEBUG_FORM_RANGES, .length = 1, .as.ranges = outside}, "a range behind the code");
    refuse((DebugAttribute){.name = 0x55, .form = DEBUG_FORM_RANGES, .as.ranges = outside}, "no range");
    refuse((DebugAttribute){.name = 0x02, .form = DEBUG_FORM_EXPRESSION, .as.bytes = &byte}, "an expression without a byte");
    refuse((DebugAttribute){.name = 0x02, .form = DEBUG_FORM_STORAGE, .length = 999}, "a symbol that does not exist");
    refuse((DebugAttribute){.name = 0x02, .form = 200}, "a form that does not exist");
    refuse((DebugAttribute){.form = DEBUG_FORM_FLAG}, "an attribute without a name");
    DebugEntry nameless = {.tag = 0x2e};
    Object o;
    open_object(&o);
    CHECK(!emit(&o, &nameless));                            /* the root is no unit */
    me_free(&o.me);
}

/* As deep as a function with a variable in every line, and all with one abbreviation. */
static void deep(void) {
    DebugEntry root = {.tag = 0x11}, *blocks = calloc(MANY, sizeof *blocks);
    DebugAttribute (*of)[2] = calloc(MANY, sizeof *of);
    for (int i = 0; i < MANY; i++) {
        of[i][0] = address(0x11, 0x10);
        of[i][1] = number(0x12, 4 + (uint64_t)i);           /* one or two bytes */
        blocks[i] = (DebugEntry){.tag = 0x0b, .attributes = of[i], .attribute_count = 2};
        debug_entry_add(i ? &blocks[i - 1] : &root, &blocks[i]);
    }
    Object o;
    open_object(&o);
    CHECK(emit(&o, &root));
    DwFile f;
    CHECK(read_back(&o, &f));
    CHECK(f.count == MANY + 1);
    if (f.count == MANY + 1) CHECK(f.entries[MANY].parent == MANY - 1 && f.entries[MANY].ranges[0].end == 0x10 + 4 + MANY - 1);
    dw_close(&f);
    me_free(&o.me);
    free(blocks);
    free(of);
}

int main(void) {
    round_trip();
    refusals();
    deep();
    printf("debug tree: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
