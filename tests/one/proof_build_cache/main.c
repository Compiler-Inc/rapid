/*
 * main.c: formal property and fault proof checker for tools/build_cache.c.
 *
 * Holds the build cache against the exact reachability / visibility model:
 *   1. Exhaustive randomized equivalence (6,000 multi-unit cyclic dependency graphs, ~21,000 unit
 *      comparisons): dependency_hash agrees iff Visible(old, u) == Visible(new, u); build key agrees
 *      iff Visible agrees AND (config, body, surface) agree; unit-order permutation, edge-order
 *      reversal, and duplicate edges never change keys; bc_plan agrees with the model on every unit.
 *   2. visible_without_bodies theorem: mutating every unit's implementation body leaves every unit's
 *      dependency_hash unchanged and changes only the edited unit's own key.
 *   3. Swift source-level fault suite: all 9 edits (body-only, private stored property, internal/private/
 *      fileprivate struct fields, private enum/typealias/func/let affecting layout or inferred types)
 *      plus private-helper body invariance, mutual cycles, conservative parse fallback, and exact_source.
 *   4. Direct invariant checks targeting planted cache faults (dependencies in key, own surface in key,
 *      3-node SCC transitivity, bc_make_key order invariance and duplicate-name rejection).
 *
 *   (no args)    default run: 6000 randomized rounds + all theorem/source/fault checks
 *   <rounds>     custom randomized round count (default 6000)
 */
#include "../../../tools/build_cache.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Deterministic PRNG (splitmix64) ---- */

static uint64_t rng_next(uint64_t *state) {
    uint64_t z = (*state += UINT64_C(0x9e3779b97f4a7c15));
    z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
    return z ^ (z >> 31);
}

static uint32_t rng_below(uint64_t *state, uint32_t bound) {
    return (uint32_t)(rng_next(state) % bound);
}

static BCDigest make_digest(uint64_t n) {
    BCDigest d = {{0}};
    memcpy(d.bytes, &n, sizeof(n));
    return d;
}

static bool digest_eq(BCDigest a, BCDigest b) {
    return memcmp(a.bytes, b.bytes, sizeof(a.bytes)) == 0;
}

/* ---- Exact formal model of Cutoff (Visible / Reaches / seenOn) ---- */

enum {
    MAX_UNITS = 6,
    MAX_DECLS = 3,
    MAX_USES = 8,
    MAX_SEEN = 64
};

typedef struct {
    uint32_t target; /* >= unit_count means missing/external provider */
    uint32_t decl;   /* 0 = whole unit surface, 1..MAX_DECLS = declaration d */
} ModelUse;

typedef struct {
    uint64_t config;
    uint64_t body;
    uint64_t whole;
    uint64_t decls[MAX_DECLS]; /* 0 = absent */
    ModelUse uses[MAX_USES];
    uint32_t use_count;
} ModelUnit;

typedef struct {
    ModelUnit units[MAX_UNITS];
    uint32_t count;
} ModelGraph;

typedef struct {
    uint32_t source;
    uint32_t unit;
    uint32_t decl;
    bool has_found;
    uint64_t found_config;
    uint64_t found_surface;
} SeenEdge;

typedef struct {
    SeenEdge items[MAX_SEEN];
    uint32_t count;
} SeenSet;

static bool seen_eq(SeenEdge a, SeenEdge b) {
    if (a.source != b.source || a.unit != b.unit || a.decl != b.decl || a.has_found != b.has_found)
        return false;
    return !a.has_found || (a.found_config == b.found_config && a.found_surface == b.found_surface);
}

static bool seen_contains(const SeenSet *set, SeenEdge edge) {
    for (uint32_t i = 0; i < set->count; ++i) {
        if (seen_eq(set->items[i], edge)) return true;
    }
    return false;
}

static void seen_add(SeenSet *set, SeenEdge edge) {
    if (!seen_contains(set, edge) && set->count < MAX_SEEN) set->items[set->count++] = edge;
}

static bool seen_set_eq(const SeenSet *a, const SeenSet *b) {
    if (a->count != b->count) return false;
    for (uint32_t i = 0; i < a->count; ++i) {
        if (!seen_contains(b, a->items[i])) return false;
    }
    return true;
}

/* Compute Visible(g, start): every seenOn(g, b, e) for every b reachable from start. */
static SeenSet model_visible(const ModelGraph *g, uint32_t start) {
    SeenSet out = {0};
    bool visited[MAX_UNITS] = {false};
    uint32_t queue[MAX_UNITS];
    uint32_t head = 0, tail = 0;

    if (start < g->count) {
        visited[start] = true;
        queue[tail++] = start;
    }
    while (head < tail) {
        uint32_t b = queue[head++];
        const ModelUnit *u = &g->units[b];
        for (uint32_t k = 0; k < u->use_count; ++k) {
            uint32_t c = u->uses[k].target;
            uint32_t d = u->uses[k].decl;
            SeenEdge edge = {.source = b, .unit = c, .decl = d, .has_found = false};
            if (c < g->count) {
                const ModelUnit *v = &g->units[c];
                uint64_t own = (d >= 1 && d <= MAX_DECLS) ? v->decls[d - 1] : 0;
                edge.has_found = true;
                edge.found_config = v->config;
                edge.found_surface = own ? own : v->whole;
                if (!visited[c]) {
                    visited[c] = true;
                    queue[tail++] = c;
                }
            }
            seen_add(&out, edge);
        }
    }
    return out;
}

/* ---- Translating ModelGraph into BCUnit[] and calling bc_compute_keys / bc_plan ---- */

typedef struct {
    char unit_names[MAX_UNITS + 2][16];
    char decl_names[MAX_DECLS + 3][16];
    BCDeclaration decl_buf[MAX_UNITS][MAX_DECLS];
    BCFingerprint fps[MAX_UNITS];
    BCDependency dep_buf[MAX_UNITS][MAX_USES + 1];
    BCUnit units[MAX_UNITS];
    uint32_t order[MAX_UNITS];
    uint32_t count;
} BuiltSnapshot;

static void build_snapshot(const ModelGraph *g, uint32_t turn, bool permute, BuiltSnapshot *s) {
    memset(s, 0, sizeof(*s));
    s->count = g->count;
    for (uint32_t i = 0; i <= g->count + 1; ++i) snprintf(s->unit_names[i], sizeof(s->unit_names[i]), "u%06u", i);
    for (uint32_t d = 0; d <= MAX_DECLS + 2; ++d) snprintf(s->decl_names[d], sizeof(s->decl_names[d]), "d%06u", d);

    for (uint32_t pos = 0; pos < g->count; ++pos) {
        uint32_t id = permute ? (pos + turn) % g->count : pos;
        s->order[pos] = id;
        const ModelUnit *u = &g->units[id];

        BCFingerprint *fp = &s->fps[pos];
        fp->source = make_digest(u->body);
        fp->implementation = make_digest(u->body);
        fp->surface = make_digest(u->whole);
        fp->declarations = s->decl_buf[pos];
        fp->count = 0;
        for (uint32_t d = 0; d < MAX_DECLS; ++d) {
            if (u->decls[d]) {
                fp->declarations[fp->count++] = (BCDeclaration){
                    .name = s->decl_names[d + 1],
                    .digest = make_digest(u->decls[d]),
                };
            }
        }

        uint32_t dep_n = 0;
        if (permute && (turn & 1u) != 0 && u->use_count > 0) {
            /* Reverse use order and duplicate the first edge: order and duplicates must not matter. */
            for (uint32_t k = u->use_count; k > 0; --k) {
                ModelUse e = u->uses[k - 1];
                s->dep_buf[pos][dep_n++] = (BCDependency){
                    .unit = s->unit_names[e.target],
                    .symbol = e.decl ? s->decl_names[e.decl] : NULL,
                };
            }
            ModelUse first = u->uses[0];
            s->dep_buf[pos][dep_n++] = (BCDependency){
                .unit = s->unit_names[first.target],
                .symbol = first.decl ? s->decl_names[first.decl] : NULL,
            };
        } else {
            for (uint32_t k = 0; k < u->use_count; ++k) {
                ModelUse e = u->uses[k];
                s->dep_buf[pos][dep_n++] = (BCDependency){
                    .unit = s->unit_names[e.target],
                    .symbol = e.decl ? s->decl_names[e.decl] : NULL,
                };
            }
        }

        s->units[pos] = (BCUnit){
            .name = s->unit_names[id],
            .fingerprint = fp,
            .configuration = make_digest(u->config),
            .dependencies = s->dep_buf[pos],
            .dependency_count = dep_n,
        };
    }
}

static bool compute_keys_by_id(const BuiltSnapshot *s, BCBuildKey out_by_id[MAX_UNITS]) {
    BCBuildKey raw[MAX_UNITS];
    if (bc_compute_keys(s->units, s->count, false, raw) != BC_OK) return false;
    for (uint32_t pos = 0; pos < s->count; ++pos) out_by_id[s->order[pos]] = raw[pos];
    return true;
}

static ModelGraph random_graph(uint64_t *rng) {
    ModelGraph g = {0};
    g.count = 1 + rng_below(rng, MAX_UNITS);
    for (uint32_t i = 0; i < g.count; ++i) {
        ModelUnit *u = &g.units[i];
        u->config = 1 + rng_below(rng, 2);
        u->body = 1 + rng_below(rng, 3);
        u->whole = 1 + rng_below(rng, 3);
        for (uint32_t d = 0; d < MAX_DECLS; ++d) u->decls[d] = rng_below(rng, 4);
        u->use_count = rng_below(rng, 4);
        for (uint32_t k = 0; k < u->use_count; ++k) {
            u->uses[k].target = rng_below(rng, g.count + 1);
            u->uses[k].decl = rng_below(rng, MAX_DECLS + 2);
        }
    }
    return g;
}

static ModelGraph random_edit(const ModelGraph *base, uint64_t *rng) {
    ModelGraph g = *base;
    uint32_t i = rng_below(rng, g.count);
    ModelUnit *u = &g.units[i];
    switch (rng_below(rng, 6)) {
    case 0: u->body += 10; break;
    case 1: u->whole += 10; break;
    case 2: u->config += 10; break;
    case 3: {
        uint32_t d = rng_below(rng, MAX_DECLS);
        u->decls[d] = u->decls[d] ? u->decls[d] + 10 : 9;
        break;
    }
    case 4:
        if (u->use_count > 0) {
            memmove(&u->uses[0], &u->uses[1], (u->use_count - 1) * sizeof(u->uses[0]));
            u->use_count--;
        }
        break;
    default:
        if (u->use_count < MAX_USES - 1) {
            memmove(&u->uses[1], &u->uses[0], u->use_count * sizeof(u->uses[0]));
            u->uses[0] = (ModelUse){
                .target = rng_below(rng, g.count + 1),
                .decl = rng_below(rng, MAX_DECLS + 2),
            };
            u->use_count++;
        }
        break;
    }
    return g;
}

/* ---- Part 1: Randomized equivalence with Visible + bc_plan ---- */

static int check_randomized_model(uint32_t rounds) {
    uint64_t rng = UINT64_C(2718281828);
    uint64_t compared = 0;
    uint64_t dep_changed = 0;
    int failures = 0;

    for (uint32_t turn = 0; turn < rounds; ++turn) {
        ModelGraph old_g = random_graph(&rng);
        ModelGraph new_g = random_edit(&old_g, &rng);

        BuiltSnapshot old_s, new_s;
        build_snapshot(&old_g, 0, false, &old_s);
        build_snapshot(&new_g, turn, true, &new_s);

        BCBuildKey ko[MAX_UNITS], kn[MAX_UNITS];
        if (!compute_keys_by_id(&old_s, ko) || !compute_keys_by_id(&new_s, kn)) {
            if (failures < 10) fprintf(stderr, "FAIL round %u: bc_compute_keys failed\n", turn);
            failures++;
            continue;
        }

        unsigned reasons_raw[MAX_UNITS] = {0};
        if (bc_plan(old_s.units, old_s.count, new_s.units, new_s.count, false, reasons_raw) != BC_OK) {
            if (failures < 10) fprintf(stderr, "FAIL round %u: bc_plan failed\n", turn);
            failures++;
            continue;
        }
        unsigned reasons[MAX_UNITS] = {0};
        for (uint32_t pos = 0; pos < new_s.count; ++pos) reasons[new_s.order[pos]] = reasons_raw[pos];

        for (uint32_t i = 0; i < old_g.count; ++i) {
            compared++;
            SeenSet vo = model_visible(&old_g, i);
            SeenSet vn = model_visible(&new_g, i);
            bool view_same = seen_set_eq(&vo, &vn);
            const ModelUnit *o = &old_g.units[i];
            const ModelUnit *n = &new_g.units[i];
            bool own_same = (o->config == n->config) && (o->body == n->body) && (o->whole == n->whole);
            if (!view_same) dep_changed++;

            bool dep_same = digest_eq(ko[i].dependency_hash, kn[i].dependency_hash);
            bool key_same = digest_eq(ko[i].key, kn[i].key);

            unsigned expected_reason = BC_UNCHANGED;
            if (o->body != n->body) expected_reason |= BC_IMPLEMENTATION;
            if (o->whole != n->whole) expected_reason |= BC_INTERFACE;
            if (o->config != n->config) expected_reason |= BC_CONFIGURATION;
            if (!view_same) expected_reason |= BC_DEPENDENCY;

            if (dep_same != view_same || key_same != (view_same && own_same) || reasons[i] != expected_reason) {
                if (failures < 10) {
                    fprintf(stderr,
                            "FAIL round %u unit %u: view_same=%d dep_same=%d own_same=%d key_same=%d reason=%u expected=%u\n",
                            turn, i, view_same, dep_same, own_same, key_same, reasons[i], expected_reason);
                }
                failures++;
            }
        }
    }

    if (rounds >= 6000 && (compared < 15000 || dep_changed <= 1000)) {
        fprintf(stderr, "FAIL randomized coverage too low: compared=%llu dep_changed=%llu\n",
                (unsigned long long)compared, (unsigned long long)dep_changed);
        failures++;
    }
    printf("%s randomized model (bc_compute_keys + bc_plan): %llu unit comparisons, %llu dep changes, %d differ\n",
           failures ? "FAIL" : "ok  ", (unsigned long long)compared, (unsigned long long)dep_changed, failures);
    return failures;
}

/* ---- Part 2: visible_without_bodies theorem ---- */

static int check_visible_without_bodies(void) {
    uint64_t rng = UINT64_C(3141592653);
    int failures = 0;
    uint64_t compared = 0;

    for (uint32_t turn = 0; turn < 500; ++turn) {
        ModelGraph old_g = random_graph(&rng);
        ModelGraph new_g = old_g;
        for (uint32_t i = 0; i < new_g.count; ++i) new_g.units[i].body += 100 + i;

        BuiltSnapshot old_s, new_s;
        build_snapshot(&old_g, 0, false, &old_s);
        build_snapshot(&new_g, turn, true, &new_s);

        BCBuildKey ko[MAX_UNITS], kn[MAX_UNITS];
        if (!compute_keys_by_id(&old_s, ko) || !compute_keys_by_id(&new_s, kn)) {
            failures++;
            continue;
        }
        for (uint32_t i = 0; i < old_g.count; ++i) {
            compared++;
            if (!digest_eq(ko[i].dependency_hash, kn[i].dependency_hash)) {
                if (failures < 10) fprintf(stderr, "FAIL visible_without_bodies round %u unit %u: dep hash changed\n", turn, i);
                failures++;
            }
            if (digest_eq(ko[i].key, kn[i].key)) {
                if (failures < 10) fprintf(stderr, "FAIL visible_without_bodies round %u unit %u: own key did not change\n", turn, i);
                failures++;
            }
        }
    }
    printf("%s visible_without_bodies: %llu compared, %d differ\n",
           failures ? "FAIL" : "ok  ", (unsigned long long)compared, failures);
    return failures;
}

/* ---- Part 3: Swift source-level fault suite (all 9 open_faults cases + regressions) ---- */

typedef struct {
    const char *what;
    const char *before;
    const char *after;
    const char *user;
    bool changes;
} SourceEdit;

#define READS_Y "func b(_ t: T) -> Int { t.y }\n"

static const SourceEdit source_edits[] = {
    {"nothing but a body",
     "func f() -> Int { 1 }\n",
     "func f() -> Int { 2 }\n",
     "func b() -> Int { f() }\n",
     false},
    {"a private stored property",
     "struct T { private var x: Int32 = 0; var y = 0 }\n",
     "struct T { private var x: Int = 0; var y = 0 }\n",
     READS_Y,
     true},
    {"an internal struct that is a field",
     "struct S { var a: Int32 = 0 }\nstruct T { var s = S(); var y = 0 }\n",
     "struct S { var a: Int = 0; var b = 0 }\nstruct T { var s = S(); var y = 0 }\n",
     READS_Y,
     true},
    {"a private struct that is a field",
     "private struct S { var a: Int32 = 0 }\nstruct T { private var s: S; var y = 0 }\n",
     "private struct S { var a: Int = 0; var b = 0 }\nstruct T { private var s: S; var y = 0 }\n",
     READS_Y,
     true},
    {"a fileprivate struct, type of the field inferred",
     "fileprivate struct S { var a: Int32 = 0 }\nstruct T { fileprivate var s = S(); var y = 0 }\n",
     "fileprivate struct S { var a: Int = 0; var b = 0 }\nstruct T { fileprivate var s = S(); var y = 0 }\n",
     READS_Y,
     true},
    {"a private enum that is a field",
     "private enum S { case a(Int32) }\nstruct T { private var s: S; var y = 0 }\n",
     "private enum S { case a(Int), b }\nstruct T { private var s: S; var y = 0 }\n",
     READS_Y,
     true},
    {"a private typealias of a field",
     "private typealias S = Int32\nstruct T { private var s: S = 0; var y = 0 }\n",
     "private typealias S = Int\nstruct T { private var s: S = 0; var y = 0 }\n",
     READS_Y,
     true},
    {"a private func that gives a field its type",
     "private func g() -> Int32 { 0 }\nstruct T { private var s = g(); var y = 0 }\n",
     "private func g() -> Int { 0 }\nstruct T { private var s = g(); var y = 0 }\n",
     READS_Y,
     true},
    {"a private let that gives an internal one its type",
     "private let g = 1\nlet h = g\n",
     "private let g = 1.5\nlet h = g\n",
     "func b() { print(h) }\n",
     true},
    {"a private helper body edit only",
     "private func g() -> Int { 1 }\nfunc f() -> Int { g() }\n",
     "private func g() -> Int { 2 }\nfunc f() -> Int { g() }\n",
     "func b() -> Int { f() }\n",
     false},
    {"an unrelated internal declaration body edit",
     "func f() -> Int { 1 }\nfunc unused() -> Int { 10 }\n",
     "func f() -> Int { 1 }\nfunc unused() -> Int { 20 }\n",
     "func b() -> Int { f() }\n",
     false},
    {"a mutual cycle with body-only edit",
     "struct A { var x: Int = 0 }\nfunc fa(_ b: B) -> Int { b.y + 1 }\n",
     "struct A { var x: Int = 0 }\nfunc fa(_ b: B) -> Int { b.y + 2 }\n",
     "struct B { var y: Int = 0 }\nfunc fb(_ a: A) -> Int { a.x }\n",
     false},
    {"a mutual cycle with layout edit",
     "struct A { var x: Int32 = 0 }\nfunc fa(_ b: B) -> Int { b.y }\n",
     "struct A { var pad: Int = 0; var x: Int32 = 0 }\nfunc fa(_ b: B) -> Int { b.y }\n",
     "struct B { var y: Int = 0 }\nfunc fb(_ a: A) -> Int { Int(a.x) }\n",
     true},
    {"conservative fallback on unparseable provider",
     "func broken( -> Int { 1\n",
     "func broken( -> Int { 2\n",
     "func b() -> Int { 0 }\n",
     true},
};

static int check_source_faults(void) {
    static const char *const names[2] = {"A.swift", "B.swift"};
    BCDigest config = make_digest(42);
    int failures = 0;
    size_t n = sizeof(source_edits) / sizeof(source_edits[0]);

    for (size_t i = 0; i < n; ++i) {
        const SourceEdit *e = &source_edits[i];
        BCBytes before[2] = {{e->before, strlen(e->before)}, {e->user, strlen(e->user)}};
        BCBytes after[2] = {{e->after, strlen(e->after)}, {e->user, strlen(e->user)}};
        BCBuildKey k1[2], k2[2];

        for (int exact = 0; exact <= 1; ++exact) {
            if (bc_swift_units(names, before, 2, config, exact != 0, k1) != BC_OK ||
                bc_swift_units(names, after, 2, config, exact != 0, k2) != BC_OK) {
                fprintf(stderr, "FAIL source fault '%s' (exact=%d): bc_swift_units failed\n", e->what, exact);
                failures++;
                continue;
            }
            bool b_changed = !digest_eq(k1[1].key, k2[1].key);
            if (b_changed != e->changes) {
                fprintf(stderr, "FAIL source fault '%s' (exact=%d): B key %s, expected %s\n",
                        e->what, exact, b_changed ? "changed" : "stayed", e->changes ? "change" : "stay");
                failures++;
            }
            /* A itself always changed in every test case. */
            if (digest_eq(k1[0].key, k2[0].key)) {
                fprintf(stderr, "FAIL source fault '%s' (exact=%d): A key did not change\n", e->what, exact);
                failures++;
            }
        }
    }
    printf("%s source-level fault suite (9 open_faults + 5 regressions x2 exact modes): %zu cases, %d failed\n",
           failures ? "FAIL" : "ok  ", n, failures);
    return failures;
}

/* ---- Part 4: Targeted fault-sensitivity and invariant checks ---- */

static int check_targeted_invariants(void) {
    int failures = 0;
    BCDigest config = make_digest(7);

    /* 1. Dependencies must affect key (planted fault: dependencies omitted from key). */
    {
        ModelGraph g1 = {.count = 2};
        g1.units[0] = (ModelUnit){.config = 1, .body = 1, .whole = 1, .uses = {{1, 0}}, .use_count = 1};
        g1.units[1] = (ModelUnit){.config = 1, .body = 1, .whole = 1};
        ModelGraph g2 = g1;
        g2.units[1].whole = 2;

        BuiltSnapshot s1, s2;
        build_snapshot(&g1, 0, false, &s1);
        build_snapshot(&g2, 0, false, &s2);
        BCBuildKey k1[MAX_UNITS], k2[MAX_UNITS];
        if (!compute_keys_by_id(&s1, k1) || !compute_keys_by_id(&s2, k2) || digest_eq(k1[0].key, k2[0].key)) {
            fprintf(stderr, "FAIL invariant: dependency surface change did not change consumer key\n");
            failures++;
        }
    }

    /* 2. Own surface must affect key even when body, config, and dependencies match
     *    (planted fault: own surface omitted from key). */
    {
        ModelGraph g1 = {.count = 1};
        g1.units[0] = (ModelUnit){.config = 1, .body = 1, .whole = 1};
        ModelGraph g2 = g1;
        g2.units[0].whole = 2;

        BuiltSnapshot s1, s2;
        build_snapshot(&g1, 0, false, &s1);
        build_snapshot(&g2, 0, false, &s2);
        BCBuildKey k1[MAX_UNITS], k2[MAX_UNITS];
        if (!compute_keys_by_id(&s1, k1) || !compute_keys_by_id(&s2, k2) || digest_eq(k1[0].key, k2[0].key)) {
            fprintf(stderr, "FAIL invariant: own surface change did not change key\n");
            failures++;
        }
    }

    /* 3. 3-node SCC cycle A -> B -> C -> A: C surface edit invalidates all 3; C body edit invalidates only C. */
    {
        ModelGraph g1 = {.count = 3};
        g1.units[0] = (ModelUnit){.config = 1, .body = 1, .whole = 1, .uses = {{1, 0}}, .use_count = 1};
        g1.units[1] = (ModelUnit){.config = 1, .body = 1, .whole = 1, .uses = {{2, 0}}, .use_count = 1};
        g1.units[2] = (ModelUnit){.config = 1, .body = 1, .whole = 1, .uses = {{0, 0}}, .use_count = 1};

        ModelGraph g_surf = g1;
        g_surf.units[2].whole = 99;
        ModelGraph g_body = g1;
        g_body.units[2].body = 99;

        BuiltSnapshot s1, ss, sb;
        build_snapshot(&g1, 0, false, &s1);
        build_snapshot(&g_surf, 1, true, &ss);
        build_snapshot(&g_body, 2, true, &sb);
        BCBuildKey k1[MAX_UNITS], ks[MAX_UNITS], kb[MAX_UNITS];
        if (!compute_keys_by_id(&s1, k1) || !compute_keys_by_id(&ss, ks) || !compute_keys_by_id(&sb, kb)) {
            fprintf(stderr, "FAIL invariant: 3-cycle bc_compute_keys failed\n");
            failures++;
        } else {
            for (uint32_t i = 0; i < 3; ++i) {
                if (digest_eq(k1[i].key, ks[i].key)) {
                    fprintf(stderr, "FAIL invariant: 3-cycle surface change missed unit %u\n", i);
                    failures++;
                }
            }
            if (!digest_eq(k1[0].key, kb[0].key) || !digest_eq(k1[1].key, kb[1].key) || digest_eq(k1[2].key, kb[2].key)) {
                fprintf(stderr, "FAIL invariant: 3-cycle body change affected wrong units\n");
                failures++;
            }
        }
    }

    /* 4. exact_source distinguishes comments/whitespace; non-exact ignores them. */
    {
        static const char *const names[1] = {"Only.swift"};
        const char *a = "func f() -> Int { 1 }\n";
        const char *b = "// comment\nfunc f() -> Int {\n    1\n}\n";
        BCBytes ba[1] = {{a, strlen(a)}}, bb[1] = {{b, strlen(b)}};
        BCBuildKey ka, kb, kae, kbe;
        if (bc_swift_units(names, ba, 1, config, false, &ka) != BC_OK ||
            bc_swift_units(names, bb, 1, config, false, &kb) != BC_OK ||
            bc_swift_units(names, ba, 1, config, true, &kae) != BC_OK ||
            bc_swift_units(names, bb, 1, config, true, &kbe) != BC_OK) {
            fprintf(stderr, "FAIL invariant: exact_source check failed to compute keys\n");
            failures++;
        } else if (!digest_eq(ka.key, kb.key) || digest_eq(kae.key, kbe.key)) {
            fprintf(stderr, "FAIL invariant: exact_source mismatch (non-exact same=%d, exact diff=%d)\n",
                    digest_eq(ka.key, kb.key), !digest_eq(kae.key, kbe.key));
            failures++;
        }
    }

    /* 5. bc_make_key: input order invariance and duplicate-name rejection. */
    {
        BCKeyInput in1[2] = {{"alpha", make_digest(1)}, {"beta", make_digest(2)}};
        BCKeyInput in2[2] = {{"beta", make_digest(2)}, {"alpha", make_digest(1)}};
        BCKeyInput dup[2] = {{"alpha", make_digest(1)}, {"alpha", make_digest(2)}};
        BCDigest k1, k2, kd;
        if (bc_make_key("unit", make_digest(3), config, in1, 2, &k1) != BC_OK ||
            bc_make_key("unit", make_digest(3), config, in2, 2, &k2) != BC_OK ||
            !digest_eq(k1, k2)) {
            fprintf(stderr, "FAIL invariant: bc_make_key order invariance failed\n");
            failures++;
        }
        if (bc_make_key("unit", make_digest(3), config, dup, 2, &kd) != BC_INVALID) {
            fprintf(stderr, "FAIL invariant: bc_make_key did not reject duplicate input names\n");
            failures++;
        }
    }

    printf("%s targeted cache invariants (5 checks): %d failed\n", failures ? "FAIL" : "ok  ", failures);
    return failures;
}

int main(int argc, char **argv) {
    uint32_t rounds = 6000;
    if (argc > 1) {
        long parsed = strtol(argv[1], NULL, 10);
        if (parsed > 0 && parsed <= 1000000) rounds = (uint32_t)parsed;
    }

    int bad = 0;
    bad += check_randomized_model(rounds);
    bad += check_visible_without_bodies();
    bad += check_source_faults();
    bad += check_targeted_invariants();

    printf("proof_build_cache: %s\n", bad ? "FAILED" : "ok");
    return bad != 0;
}
