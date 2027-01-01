/*
 * stock_list.c: reads the tree that the stock compiler prints with `-dump-ast -dump-ast-format json` and writes
 * one line per expression, for compare.c. Types and declarations stay mangled; swift-demangle turns them into text
 * afterwards.
 *
 *   F <file name>
 *   E <start> <end> <kind> <type> <type after the implicit conversions around it> <declaration> <flags>
 *
 * Fields are divided by tabs, an empty one is `-`. Flags: t throws, i implicit, h the call goes to another
 * actor, l a place, u it cannot be seen whether it is one.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Text { const char *at; size_t len; } Text;

typedef struct Node {
    struct Node *parent;
    Text key;                       /* under which it hangs in the parent */
    Text kind, type, usr, crossing;
    long start, end;
    bool implicit, nothrow, has_nothrow, throws;
} Node;

static const char *p, *stop;
static uint32_t drafts;             /* around the node: initial values as they were before all conversions */

static void fail(const char *why) {
    fprintf(stderr, "stock_list: %s\n", why);
    exit(1);
}

static bool is(Text t, const char *s) { return t.len == strlen(s) && !memcmp(t.at, s, t.len); }

static bool ends(Text t, const char *s) {
    size_t n = strlen(s);
    return t.len >= n && !memcmp(t.at + t.len - n, s, n);
}

static void blank(void) {
    while (p < stop && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) ++p;
}

static Text string(void) {
    if (p >= stop || *p != '"') fail("a string is missing");
    const char *from = ++p;
    while (p < stop && *p != '"') p += *p == '\\' ? 2 : 1;
    if (p >= stop) fail("a string without an end");
    return (Text){from, (size_t)(p++ - from)};
}

static void put(Text t) {
    putchar('\t');
    if (!t.len) putchar('-');
    for (size_t i = 0; i < t.len; ++i) putchar(t.at[i] == '\t' ? ' ' : t.at[i]);
}

static void put_usr(Text t) {
    if (t.len > 2 && t.at[0] == 's' && t.at[1] == ':') {
        printf("\t$s%.*s", (int)(t.len - 2), t.at + 2);
        return;
    }
    put(t);
}

/* The conversions around an expression are implicit nodes that hold nothing else. */
static bool converts(const Node *n) {
    return n && n->implicit && (ends(n->kind, "_expr") || is(n->kind, "inject_into_optional")) &&
           !is(n->kind, "autoclosure_expr") && !is(n->kind, "rebind_self_in_constructor_expr") &&
           !is(n->kind, "opaque_value_expr") && !is(n->kind, "dot_syntax_call_expr") && !is(n->kind, "call_expr");
}

/* The JSON does not say which types are `@lvalue`. A place is read by a load, passed on as `&x` or assigned to, or it
 * is part of such a place; the base of a member that is one may also be a class. Behind an opening it is loaded. */
static const char *place_flag(const Node *n) {
    const Node *up = n->parent;
    if (!up || !up->kind.len) return "";
    if (is(up->kind, "load_expr") || is(up->kind, "inout_expr")) return "l";
    if (is(up->kind, "assign_expr")) return is(n->key, "dest") ? "l" : "";
    if (is(up->kind, "paren_expr") || is(up->kind, "force_value_expr") || is(up->kind, "bind_optional_expr") ||
        is(up->kind, "tuple_expr") || is(up->kind, "optional_evaluation_expr"))
        return place_flag(up);
    bool part = is(up->kind, "member_ref_expr") || is(up->kind, "subscript_expr") || is(up->kind, "tuple_element_expr");
    if (is(up->kind, "open_existential_expr") || is(up->kind, "keypath_application_expr")) return "u";
    return part && is(n->key, "base") && *place_flag(up) ? "u" : "";
}

/* The fields of a node come before its parts, so all that is known of the parents here is final. */
static void write_node(const Node *n) {
    if (drafts || n->start < 0 || !ends(n->kind, "_expr")) return;
    Text want = n->type, type = n->type;
    const Node *child = n;
    for (const Node *up = n->parent; converts(up) && is(child->key, "sub_expr"); child = up, up = up->parent) {
        if (up->type.len) want = up->type;
        if (is(up->kind, "optional_evaluation_expr")) type = want;        /* the end of a chain with `?` */
    }
    printf("E\t%ld\t%ld", n->start, n->end);
    put(n->kind);
    put(type);
    put(want);
    put_usr(n->usr);
    printf("\t%s%s%s%s.\n", place_flag(n), n->throws || (n->has_nothrow && !n->nothrow) ? "t" : "",
           n->implicit ? "i" : "",
           n->crossing.len && !is(n->crossing, "none") && !ends(n->crossing, "callee='nonisolated'}") ? "h" : "");
}

static void value(Node *parent, Text key);

static long number(void) {
    char *after = NULL;
    long n = strtol(p, &after, 10);
    if (after == p) fail("a number is missing");
    p = after;
    return n;
}

static void range(Node *n) {
    if (*p != '{') { value(NULL, (Text){0}); return; }
    ++p;
    for (;;) {
        blank();
        if (*p == '}') { ++p; return; }
        if (*p == ',') { ++p; continue; }
        Text key = string();
        blank();
        ++p;
        blank();
        if (*p == '"' || *p == '{') { value(NULL, (Text){0}); continue; }
        long at = number();
        if (is(key, "start")) n->start = at;
        if (is(key, "end")) n->end = at;
    }
}

static bool truth(void) {
    bool yes = *p == 't';
    value(NULL, (Text){0});
    return yes;
}

static void object(Node *parent, Text at) {
    Node n = {.parent = parent, .key = at, .start = -1, .end = -1};
    bool written = false;
    ++p;
    for (;;) {
        blank();
        if (p >= stop) fail("an object without an end");
        if (*p == '}') { ++p; break; }
        if (*p == ',') { ++p; continue; }
        Text key = string();
        blank();
        if (*p != ':') fail("a colon is missing");
        ++p;
        blank();
        bool text = *p == '"';
        if (is(key, "_kind") && text) n.kind = string();
        else if (is(key, "type") && text) n.type = string();
        else if (is(key, "isolation_crossing") && text) n.crossing = string();
        else if (is(key, "filename") && text && is(n.kind, "source_file")) {
            Text name = string();
            printf("F\t%.*s\n", (int)name.len, name.at);
        } else if (is(key, "range")) range(&n);
        else if (is(key, "implicit")) n.implicit = truth();
        else if (is(key, "nothrow")) n.has_nothrow = true, n.nothrow = truth();
        else if (is(key, "throws")) n.throws = *p != 'f', value(NULL, key);
        else if (is(key, "decl_usr") && text) {
            Text usr = string();
            if (parent && !parent->usr.len) parent->usr = usr;
        } else {
            /* The declaration of a reference is an object of its own, which belongs to the line. */
            if (!written && *p == '{' && !is(key, "decl")) { write_node(&n); written = true; }
            bool draft = is(key, "original_init");
            drafts += draft;
            value(&n, key);
            drafts -= draft;
        }
    }
    if (!written) write_node(&n);
}

static void value(Node *parent, Text key) {
    blank();
    if (p >= stop) fail("a value is missing");
    if (*p == '{') { object(parent, key); return; }
    if (*p == '"') { string(); return; }
    if (*p == '[') {
        ++p;
        for (;;) {
            blank();
            if (p >= stop) fail("a list without an end");
            if (*p == ']') { ++p; return; }
            if (*p == ',') { ++p; continue; }
            value(parent, (Text){0});
        }
    }
    while (p < stop && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\n') ++p;
}

int main(void) {
    size_t cap = 1u << 20, len = 0;
    char *text = malloc(cap);
    while (text) {
        len += fread(text + len, 1, cap - len, stdin);
        if (len < cap) break;
        char *grown = realloc(text, cap *= 2);
        if (!grown) free(text);
        text = grown;
    }
    if (!text) fail("no memory");
    p = text;
    stop = text + len;
    for (blank(); p < stop; blank()) value(NULL, (Text){0});
    free(text);
    return 0;
}
