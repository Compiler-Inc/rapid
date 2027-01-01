/*
 * break_test.c: tools/sil_to_ir.c on text that no compiler has printed. Build it with -fsanitize=address,undefined.
 *
 *     break_test DIR               tests; DIR is this folder
 *     break_test --big N           prints a module with N structs and functions, to measure the time of the tool
 *
 * Whatever the text is, the tool must end, stay inside its memory, and either convert a function or name a reason.
 */
#define main sil_to_ir_main
#include "../../../../tools/sil_to_ir.c"
#undef main

static uint32_t failures, runs;

typedef struct Outcome { uint32_t funcs, converted, reasons; char *text; } Outcome;

static Outcome convert(Arena *a, const char *names, StrView sil) {
    Program pg;
    memset(&pg, 0, sizeof pg);
    arena_init(&pg.arena, 1u << 16);
    pg.module = sv_from_cstr("M");
    read_tables(&pg);
    if (names) read_names(&pg, names);
    char *own = malloc(sil.len + 1u);              /* exactly as long as the text, so that a step too far is seen */
    if (!own) die("memory", "");
    memcpy(own, sil.ptr, sil.len);
    own[sil.len] = 0;
    OneText out = {a, NULL, 0, 0};
    convert_file(&pg, "t.sil", sv_make(own, sil.len), &out);
    free(own);
    puts_(&out, "");
    Outcome r = {pg.funcs, pg.converted, pg.reasons.items.count, out.items ? out.items : ""};
    arena_free(&pg.arena);
    runs++;
    return r;
}

static void expect(bool good, const char *what) {
    if (good) return;
    failures++;
    fprintf(stderr, "failed: %s\n", what);
}

/* One function around `body`; `decls` stands before it. */
static StrView module(Arena *a, const char *decls, const char *sig, const char *body) {
    return sv_from_cstr(one_printf(a, "sil_stage raw\n\nimport Builtin\nimport Swift\n\n%s\n// f\nsil hidden [ossa] @f : $%s {\n%s}"
                                      " // end sil function 'f'\n", decls, sig, body));
}

static void converts(Arena *a, const char *names, const char *what, StrView sil, const char *wanted) {
    Outcome r = convert(a, names, sil);
    bool good = r.funcs == r.converted && !r.reasons && (!wanted || strstr(r.text, wanted));
    expect(good, what);
    if (!good) fprintf(stderr, "%.1500s\n", r.text);
}
static void refuses(Arena *a, const char *names, const char *what, StrView sil) {
    Outcome r = convert(a, names, sil);
    expect(r.reasons > 0 && r.converted == 0, what);
}

static uint32_t next_random(uint32_t *state) { return *state = *state * 1664525u + 1013904223u; }

/* The declarations of forms.sil with one function each time, cut off or damaged. */
static void damaged(Arena *a, const char *names, StrView all) {
    const char *end = all.ptr + all.len, *items = strstr(all.ptr, "\n// ");
    ONE_VEC(StrView) funcs = {0};
    Arena keep;
    arena_init(&keep, 1u << 12);
    for (const char *p = items; p && p < end; p = strstr(p + 1, "\n// ")) {
        const char *next = strstr(p + 1, "\n// ");
        *ONE_PUSH(&keep, &funcs) = sv_range(p, next ? next : end);
    }
    uint32_t state = 7;
    for (uint32_t i = 0; i < funcs.count; i++) {
        StrView f = funcs.items[i];
        uint32_t head = (uint32_t)(items - all.ptr), size = head + f.len;
        char *text = arena_alloc(a, size + 64u, 1), *whole = arena_alloc(a, size + 64u, 1);
        memcpy(whole, all.ptr, head);
        memcpy(whole + head, f.ptr, f.len);
        for (uint32_t cut = 0; cut < f.len; cut += 1 + next_random(&state) % 97) {
            Arena out;
            arena_init(&out, 1u << 14);
            convert(&out, names, sv_make(whole, head + cut));
            arena_free(&out);
        }
        for (uint32_t n = 0; n < 40; n++) {
            static const char odd[] = "()[]{}<>\"`@$%#,.:;!-=*&\\/ \n0A_\xcf\x84\xff";
            memcpy(text, whole, size);
            for (uint32_t k = 0; k <= n % 3; k++) {
                uint32_t at = (n & 1 ? head : 0) + next_random(&state) % (n & 1 ? f.len : size);
                text[at] = odd[next_random(&state) / 256 % sizeof odd];
            }
            Arena out;
            arena_init(&out, 1u << 14);
            Outcome r = convert(&out, names, sv_make(text, size));
            expect(r.converted <= r.funcs, "more converted than there are");
            expect(r.converted == r.funcs || r.reasons, "a function is missing without a reason");
            arena_free(&out);
        }
        arena_reset(a);
    }
    arena_free(&keep);
}

static char *repeated(Arena *a, const char *open, uint32_t n, const char *middle, const char *close) {
    OneText t = {a, NULL, 0, 0};
    for (uint32_t i = 0; i < n; i++) puts_(&t, open);
    puts_(&t, middle);
    for (uint32_t i = 0; i < n; i++) puts_(&t, close);
    return t.items;
}

static void nesting(Arena *a, const char *names) {
    static const struct { const char *open, *middle, *close; } forms[] = {
        {"Optional<", "Int", ">"}, {"(", "Int, Int", ", Int)"}, {"@callee_guaranteed (", "Int", ") -> ()"}, {"[", "Int", "]"},
    };
    for (size_t i = 0; i < sizeof forms / sizeof *forms; i++) {
        for (uint32_t depth = 1; depth <= 100000; depth *= 10) {
            char *type = repeated(a, forms[i].open, depth, forms[i].middle, forms[i].close);
            StrView sil = module(a, "", "@convention(thin) () -> ()", one_printf(a, "bb0:\n  %%0 = alloc_stack $%s\n  dealloc_stack %%0 : $*%s\n"
                                 "  %%2 = tuple ()\n  return %%2 : $()\n", type, type));
            Outcome r = convert(a, names, sil);
            expect(r.converted == r.funcs || r.reasons, "nested type without a reason");
            if (depth <= 1000 && i != 2) expect(r.converted == 1, "a type nested up to 1000 times");
        }
    }
    arena_reset(a);
    refuses(a, names, "brackets that never close", module(a, "", "@convention(thin) () -> ()",
            one_printf(a, "bb0:\n  %%0 = alloc_stack $%s\n", repeated(a, "Array<", 50000, "Int", ""))));
}

static void protocols(Arena *a, const char *names) {
    const char *sig = "@convention(thin) <T where T : P0> (@in_guaranteed T) -> ()",
               *body = "bb0(%0 : $*T):\n  %1 = metatype $@thick T.Item.Type\n  %2 = tuple ()\n  return %2 : $()\n";
    converts(a, names, "protocols that name each other", module(a, "protocol P0 : P1 {\n}\nprotocol P1 : P0 {\n  associatedtype Item\n}\n",
             sig, body), "$0_0.[M.P1]Item");
    OneText d = {a, NULL, 0, 0};
    for (int i = 0; i < 60; i++) one_text(&d, "protocol P%d : L%d, R%d {\n}\nprotocol L%d : P%d {\n}\nprotocol R%d : P%d {\n}\n", i, i, i, i, i + 1, i, i + 1);
    puts_(&d, "protocol P60 {\n  associatedtype Item\n}\n");
    converts(a, names, "60 diamonds of protocols", module(a, d.items, sig, body), "$0_0.[M.P60]Item");
    refuses(a, names, "a member that two protocols declare", module(a, "protocol A {\n  associatedtype Item\n}\nprotocol B {\n  associatedtype Item\n}\n"
            "protocol P0 : A, B {\n}\n", sig, body));
    refuses(a, names, "a member that no protocol declares", module(a, "protocol P0 {\n}\n", sig, body));
}

static void names_and_numbers(Arena *a, const char *names) {
    const char *sig = "@convention(thin) () -> ()", *tail = "  %9 = tuple ()\n  return %9 : $()\n";
    converts(a, names, "a type inside of another", module(a, "struct A {\n  struct B {\n    struct C {\n    }\n  }\n}\n", sig,
             one_printf(a, "bb0:\n  %%0 = metatype $@thin A.B.C.Type\n%s", tail)), "M.A.B.C.Type");
    converts(a, names, "a type named Type", module(a, "struct A {\n  struct `Type` {\n  }\n}\n", sig,
             one_printf(a, "bb0:\n  %%0 = metatype $@thin A.`Type`.Type\n%s", tail)), "M.A.`Type`.Type");
    refuses(a, names, "a type of the module with the name of one in Swift", module(a, "struct Set {\n}\n", sig,
            one_printf(a, "bb0:\n  %%0 = metatype $@thin Set.Type\n%s", tail)));
    refuses(a, names, "a type that is nowhere", module(a, "", sig, one_printf(a, "bb0:\n  %%0 = metatype $@thin Nowhere.Type\n%s", tail)));
    refuses(a, names, "number of a value", module(a, "", sig, "bb0:\n  %4294967295 = tuple ()\n  return %4294967295 : $()\n"));
    refuses(a, names, "number of a value past 32 bits", module(a, "", sig, "bb0:\n  %99999999999999999999 = tuple ()\n  return %0 : $()\n"));
    refuses(a, names, "number of a block", module(a, "", sig, "bb4000000000:\n  %0 = tuple ()\n  return %0 : $()\n"));
    refuses(a, names, "a value without definition", module(a, "", sig, "bb0:\n  return %7 : $()\n"));
    refuses(a, names, "a cast of a borrowed object", module(a, "class A {\n}\nclass B : A {\n}\n", "@convention(thin) (@guaranteed A) -> ()",
            one_printf(a, "bb0(%%0 : @guaranteed $A):\n  checked_cast_br A in %%0 : $A to B, bb1, bb2\n\nbb1(%%2 : @guaranteed $B):\n  br bb3\n\n"
                       "bb2(%%4 : @guaranteed $A):\n  br bb3\n\nbb3:\n%s", tail)));
    refuses(a, names, "drop_deinit of an address", module(a, "struct A : ~Copyable {\n  deinit\n}\n", "@convention(thin) (@in A) -> ()",
            one_printf(a, "bb0(%%0 : $*A):\n  %%1 = drop_deinit %%0 : $*A\n%s", tail)));
    const char *bits = "bb0(%%0 : $Builtin.%s):\n  %%1 = integer_literal $Builtin.%s, -1\n  %%2 = integer_literal $Builtin.%s, 0\n"
                       "  switch_value %%0 : $Builtin.%s, case %%1: bb1, case %%2: bb1\n\nbb1:\n%s";
    converts(a, names, "the bit of a switch_value", module(a, "", "@convention(thin) (Builtin.Int1) -> ()",
             one_printf(a, bits, "Int1", "Int1", "Int1", "Int1", tail)), "case 1: bb1, case 0: bb1");
    refuses(a, names, "a case below zero", module(a, "", "@convention(thin) (Builtin.Int8) -> ()", one_printf(a, bits, "Int8", "Int8", "Int8", "Int8", tail)));
}

static void blocks_and_closures(Arena *a, const char *names) {
    const char *decls = "enum E {\n  case a\n  case b(size: Int)\n  case c(Int, Int)\n}\nclass C {\n}\n", *sig = "@convention(thin) (E) -> ()",
               *tail = "  %9 = tuple ()\n  return %9 : $()\n";
    converts(a, names, "a default that stands for one case", module(a, decls, sig, one_printf(a,
             "bb0(%%0 : $E):\n  switch_enum %%0 : $E, case #E.a!enumelt: bb1, case #E.c!enumelt: bb2, default bb3 // #E.b!enumelt\n\n"
             "bb1:\n  br bb4\n\nbb2(%%2 : $(Int, Int)):\n  br bb4\n\nbb3(%%3 : $(size: Int)):\n"
             "  %%4 = destructure_tuple %%3 : $(size: Int)\n  %%5 = move_value [var_decl] %%4 : $Int\n  br bb4\n\nbb4:\n%s", tail)),
             "case #M.E.b!enumelt: bb3\nbb1:\n  br bb4\nbb2(%1 : $(Swift.Int, Swift.Int)):\n  br bb4\nbb3(%2 : $Swift.Int):\n  %3 = move_value %2\n");
    converts(a, names, "a default for several cases", module(a, decls, sig, one_printf(a,
             "bb0(%%0 : $E):\n  switch_enum %%0 : $E, case #E.b!enumelt: bb1, default bb2\n\nbb1(%%1 : $(size: Int)):\n  br bb3\n\nbb2:\n  br bb3\n\nbb3:\n%s", tail)),
             "bb2(%2 : $M.E):\n  br bb3");
    refuses(a, names, "a default block with two ways in", module(a, decls, sig, one_printf(a,
            "bb0(%%0 : $E):\n  switch_enum %%0 : $E, case #E.b!enumelt: bb1, default bb2\n\nbb1(%%1 : $(size: Int)):\n  br bb2\n\nbb2:\n%s", tail)));
    const char *closure = "bb0(%%0 : @guaranteed $C):\n  %%1 = function_ref @g : $@convention(thin) (@guaranteed C) -> ()\n"
                          "  %%2 = copy_value %%0 : $C\n  %%3 = partial_apply [callee_guaranteed] [on_stack] %%1(%%2) : $@convention(thin) (@guaranteed C) -> ()\n"
                          "  %%4 = alloc_stack $Int\n  destroy_value %%3 : $@noescape @callee_guaranteed () -> ()\n%s%s%s";
    const char *end = "  dealloc_stack %4 : $*Int\n", *captured = "  destroy_value %2 : $C\n", *lent = "@convention(thin) (@guaranteed C) -> ()";
    converts(a, names, "a closure below something newer", module(a, decls, lent, one_printf(a, closure, end, captured, tail)),
             "  dealloc_stack %4\n  dealloc_stack %3\n  destroy_value %2\n");
    refuses(a, names, "a capture that ends too early", module(a, decls, lent, one_printf(a, closure, captured, end, tail)));
    refuses(a, names, "a closure that hides what ends", module(a, decls, lent,
            one_printf(a, "bb0(%%0 : @guaranteed $C):\n  %%1 = alloc_stack $Int\n  %%2 = function_ref @g : $@convention(thin) (@guaranteed C) -> ()\n"
                       "  %%3 = partial_apply [callee_guaranteed] [on_stack] %%2(%%0) : $@convention(thin) (@guaranteed C) -> ()\n"
                       "  dealloc_stack %%1 : $*Int\n  destroy_value %%3 : $@noescape @callee_guaranteed () -> ()\n%s", tail)));
}

static void odd_files(Arena *a, const char *names) {
    static const char nul[] = "sil_stage raw\n\nsil @f : $@convention(thin) () -> () {\nbb0:\n  %0 = tu\0ple ()\n  return %0 : $()\n}\n";
    refuses(a, names, "empty text", sv_make("", 0));
    refuses(a, names, "one line feed", sv_from_cstr("\n"));
    refuses(a, names, "no SIL at all", sv_from_cstr("hello"));
    refuses(a, names, "a zero byte", sv_make(nul, sizeof nul - 1));
    Outcome r = convert(a, names, sv_from_cstr("sil_stage raw"));
    expect(!r.reasons && !r.funcs, "a module without anything");
    refuses(a, names, "text ends in a function", sv_from_cstr("sil_stage raw\n\nsil @f : $@convention(thin) () -> () {\nbb0:\n"));
    /* A line far longer than any buffer. */
    char *wide = repeated(a, "Int, ", 200000, "Int", "");
    converts(a, names, "a tuple with 200001 parts", module(a, "", "@convention(thin) () -> ()",
             one_printf(a, "bb0:\n  %%0 = alloc_stack $(%s)\n  dealloc_stack %%0 : $*(%s)\n  %%2 = tuple ()\n  return %%2 : $()\n", wide, wide)), NULL);
}

static void big(uint32_t n) {
    printf("sil_stage raw\n\nimport Builtin\nimport Swift\n\nprotocol P {\n  associatedtype Item\n}\n\n");
    for (uint32_t i = 0; i < n; i++) printf("struct S%u {\n  @_hasStorage var x: Int { get set }\n  struct Part {\n  }\n}\n\n", i);
    for (uint32_t i = 0; i < n; i++) {
        printf("// f%u\nsil hidden [ossa] @f%u : $@convention(thin) <T where T : P> (@inout S%u, @in_guaranteed T) -> Int {\n"
               "bb0(%%0 : $*S%u, %%1 : $*T):\n  %%2 = begin_access [read] [unknown] %%0 : $*S%u\n  %%3 = struct_element_addr %%2 : $*S%u, #S%u.x\n"
               "  %%4 = load [trivial] %%3 : $*Int\n  end_access %%2 : $*S%u\n  %%6 = metatype $@thick T.Item.Type\n"
               "  %%7 = metatype $@thin S%u.Part.Type\n  br bb1(%%4 : $Int)\n\nbb1(%%9 : $Int):\n  return %%9 : $Int\n"
               "} // end sil function 'f%u'\n\n", i, i, i, i, i, i, i, i, i, i);
    }
}

typedef struct Job { const char *dir; } Job;
static void *all_tests(void *p) {
    const Job *job = p;
    Arena a, keep;
    arena_init(&a, 1u << 20);
    arena_init(&keep, 1u << 16);
    const char *names = one_printf(&keep, "%s/sdk.names", job->dir);
    odd_files(&a, names);
    names_and_numbers(&a, names);
    protocols(&a, names);
    blocks_and_closures(&a, names);
    nesting(&a, names);
    arena_reset(&a);
    damaged(&a, names, read_file(&keep, one_printf(&keep, "%s/forms.sil", job->dir)));
    damaged(&a, names, read_file(&keep, one_printf(&keep, "%s/refused.sil", job->dir)));
    arena_free(&a);
    arena_free(&keep);
    return NULL;
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "--big")) { big((uint32_t)strtoul(argv[2], NULL, 10)); return 0; }
    if (argc != 2) die("usage", "break_test DIR | break_test --big N");
    Job job = {argv[1]};
    pthread_t thread;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    if (pthread_attr_setstacksize(&attr, (size_t)1 << 30) || pthread_create(&thread, &attr, all_tests, &job)) die("no thread", strerror(errno));
    pthread_join(thread, NULL);
    printf("break_test: %u texts, %u failures\n", runs, failures);
    return failures ? 1 : 0;
}
