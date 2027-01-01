/*
 * stock_tables.c: picks the tables out of the stock compiler's own dumps, for stock.sh.
 *
 *     stock_tables slots <file.ll>       what each class descriptor lists, with mangled names
 *     stock_tables witnesses <file.sil>  each witness table with the function that every thunk calls
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Text { const char *at; size_t len; } Text;
typedef struct Pair { Text key, value; } Pair;
typedef struct Pairs { Pair *items; size_t count, room; } Pairs;

static void *grow(void *items, size_t *room, size_t size) {
    *room = *room ? *room * 2 : 64;
    items = realloc(items, *room * size);
    if (!items) exit(3);
    return items;
}

static void add_pair(Pairs *p, Text key, Text value) {
    if (p->count == p->room) p->items = grow(p->items, &p->room, sizeof *p->items);
    p->items[p->count++] = (Pair){key, value};
}

static bool same(Text a, Text b) { return a.len == b.len && !memcmp(a.at, b.at, a.len); }

static const Text *find(const Pairs *p, Text key) {
    for (size_t i = 0; i < p->count; i++) {
        if (same(p->items[i].key, key)) return &p->items[i].value;
    }
    return NULL;
}

/* `what` within [at, end). */
static const char *seek(const char *at, const char *end, const char *what) {
    const size_t len = strlen(what);
    for (; at && at + len <= end; at++) {
        if (!memcmp(at, what, len)) return at;
    }
    return NULL;
}

static Text until(const char *at, const char *end, const char *stops) {
    const char *e = at;
    while (e < end && !strchr(stops, *e)) e++;
    return (Text){at, (size_t)(e - at)};
}

static const char *line_end(const char *at) {
    const char *e = strchr(at, '\n');
    return e ? e : at + strlen(at);
}

/* ---- Class descriptors ---- */

/* The name behind the next `ptrtoint (ptr @`. */
static Text next_symbol(const char **at, const char *end) {
    const char *s = seek(*at, end, "ptrtoint (ptr @");
    if (!s) return (Text){end, 0};
    s += strlen("ptrtoint (ptr @");
    s += *s == '"';
    const Text t = until(s, end, "\", )");
    *at = t.at + t.len;
    return t;
}

typedef struct Class { Text symbol; unsigned first; Pairs added; const char *body, *end; } Class;

static bool read_class(const char *at, const char *end, Class *c) {
    const char *types = seek(at, end, "constant <{ "), *body = types ? seek(types, end, "}> <{ ") : NULL;
    const char *method = body ? seek(types, body, "%swift.method_") : NULL;
    if (at[0] != '@' || !method) return false;
    *c = (Class){.symbol = until(at + 1 + (at[1] == '"'), end, "\" "), .body = body, .end = end};
    if (c->symbol.len < 2 || memcmp(c->symbol.at + c->symbol.len - 2, "Mn", 2)) return false;
    for (const char *p = types; p < method; p++) c->first += *p == ',';
    for (const char *p = body; (p = seek(p, end, "%swift.method_descriptor { ")); ) {
        const Text t = next_symbol(&p, end);
        add_pair(&c->added, t, t);
    }
    return true;
}

static void print_overrides(const Class *c, const Class *all, size_t count) {
    for (const char *p = c->body; (p = seek(p, c->end, "%swift.method_override_descriptor { ")); ) {
        const Text base = next_symbol(&p, c->end);
        char slot[1024];
        snprintf(slot, sizeof slot, "@\"%.*s\", i32 0, i32 ", (int)base.len, base.at);
        const char *k = seek(p, c->end, slot);
        if (!k) return;
        const unsigned long number = strtoul(k + strlen(slot), NULL, 10);
        p = k;
        const Text use = next_symbol(&p, c->end);
        for (size_t i = 0; i < count; i++) {
            if (!same(all[i].symbol, base) || number - all[i].first >= all[i].added.count) continue;
            const Text t = all[i].added.items[number - all[i].first].key;
            printf("  for %.*s use %.*s\n", (int)t.len, t.at, (int)use.len, use.at);
        }
    }
}

static void print_slots(const char *text) {
    Class *all = NULL;
    size_t count = 0, room = 0;
    for (const char *at = text; *at; ) {
        const char *end = line_end(at);
        if (count == room) all = grow(all, &room, sizeof *all);
        count += read_class(at, end, &all[count]);
        at = end + (*end != 0);
    }
    for (size_t i = 0; i < count; i++) {
        printf("class %.*s\n", (int)all[i].symbol.len - 2, all[i].symbol.at);
        for (size_t k = 0; k < all[i].added.count; k++) {
            printf("  new %.*s\n", (int)all[i].added.items[k].key.len, all[i].added.items[k].key.at);
        }
        print_overrides(&all[i], all, count);
    }
    for (size_t i = 0; i < count; i++) free(all[i].added.items);
    free(all);
}

/* ---- Witness tables ---- */

static Text comment_of(const char *at, const char *end) {
    const char *c = seek(at, end, "// ");
    return c ? (Text){c + 3, (size_t)(end - c - 3)} : (Text){end, 0};
}

/* `#Sup.s1: (Sup) -> () -> ()` of a vtable, `#Sup.s1 : (Sup) -> () -> (), $` of a call: the name and the type. */
static char *slot_key(const char *at, const char *end) {
    const char *stop = seek(at, end, " : @");
    if (!stop) stop = seek(at, end, ", $");
    if (!stop) stop = end;
    char *key = malloc((size_t)(stop - at) + 1), *to = key;
    if (!key) exit(3);
    for (; at < stop; at++) {
        if (*at != ' ') *to++ = *at;
    }
    *to = 0;
    return key;
}

/* What the function starting at `at` calls first. */
static Text callee(const char *at, const Pairs *slots) {
    for (; *at && *at != '}'; at = line_end(at) + 1) {
        const char *end = line_end(at), *s;
        if ((s = seek(at, end, "// function_ref "))) return (Text){s + 16, (size_t)(end - s - 16)};
        if ((s = seek(at, end, "class_method "))) {
            char *key = slot_key(strchr(s, '#'), end);
            const Text *t = find(slots, (Text){key, strlen(key)});
            free(key);
            if (t) return *t;
            return until(strchr(s, '#') + 1, end, " ");             /* an init that the class inherits */
        }
        if ((s = seek(at, end, "= enum "))) return until(strchr(s, '#') + 1, end, ",!");
        if (!*end) break;
    }
    return (Text){"?", 1};
}

static void print_witnesses(const char *text) {
    Pairs thunks = {0}, slots = {0};
    bool table = false;
    for (const char *at = text; *at; ) {
        const char *end = line_end(at);
        const char *name = !strncmp(at, "sil ", 4) ? seek(at, end, "@$s") : NULL;
        if (!strncmp(at, "  #", 3)) {
            char *key = slot_key(at + 2, end);
            add_pair(&slots, (Text){key, strlen(key)}, comment_of(at, end));
        } else if (name) {
            const Text t = until(name + 1, end, " ");
            if (t.len > 2 && !memcmp(t.at + t.len - 2, "TW", 2)) add_pair(&thunks, t, (Text){end, 0});
        }
        at = end + (*end != 0);
    }
    for (const char *at = text; *at; ) {
        const char *end = line_end(at), *s;
        if (!strncmp(at, "sil_witness_table", 17)) table = true;
        if (*at == '}') table = false;
        if (table && (s = seek(at, end, "  method "))) {
            const char *symbol = seek(at, end, " : @");
            const Text c = comment_of(at, end);
            const char *in = seek(c.at, end, " in conformance ");
            const Text *body = symbol ? find(&thunks, until(symbol + 4, end, " \t")) : NULL;
            const Text to = body ? callee(body->at, &slots) : (Text){"nothing", 7};
            const char *stop = in ? in : end, *init = seek(to.at, to.at + to.len, ".init!allocator");
            const char *labels = init ? seek(c.at, stop, "(") : NULL;
            printf("  %.*s = ", (int)(stop - c.at), c.at);
            if (!labels) printf("%.*s\n", (int)to.len, to.at);
            else printf("%.*s.__allocating_init%.*s\n", (int)(init - to.at), to.at, (int)(stop - labels), labels);
        } else if (table) {
            printf("%.*s\n", (int)(end - at), at);
        }
        at = end + (*end != 0);
    }
    for (size_t i = 0; i < slots.count; i++) free((char *)(size_t)slots.items[i].key.at);
    free(slots.items);
    free(thunks.items);
}

int main(int argc, char **argv) {
    FILE *f = argc == 3 ? fopen(argv[2], "rb") : NULL;
    if (!f || fseek(f, 0, SEEK_END)) return 2;
    const size_t size = (size_t)ftell(f);
    char *text = malloc(size + 1);
    rewind(f);
    if (!text || fread(text, 1, size, f) != size) return 2;
    text[size] = 0;
    fclose(f);
    if (!strcmp(argv[1], "slots")) print_slots(text);
    else print_witnesses(text);
    free(text);
    return 0;
}
