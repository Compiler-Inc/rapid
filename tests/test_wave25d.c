/*
 * test_wave25d.c — Wave-25D bidirectional constraint solver expansion suite.
 * Tests 72 differential probes against `xcrun swiftc -typecheck` (Swift 6.4.4):
 *   1. Implicit integer-literal coercion to CGFloat/Double/Float & SE-0307 ops
 *   2. Chained implicit member lookups (.red.opacity(0.5), .system.bold(), .leading)
 *   3. Generic method-call inference & where-clause substitution (items.map { $0.id }, dict.values.sorted())
 *   4. Trailing-closure multi-statement return inference + operator overloads (+, -, *, ==, <, ~=)
 *
 * Build with src/{arena,ast,lexer,parser,typecheck}.c and
 * sdk/{rapidmod,sdk_swift,sdk_swift_v2}.c.
 */
#include "../src/parser.h"
#include "../src/typecheck.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct Probe {
    const char *name;
    const char *src;
    bool expect_ok;
    const char *expect_var;   /* NULL if not checked */
    const char *expect_type;  /* NULL if not checked */
} Probe;

static int g_pass = 0;
static int g_fail = 0;
static int g_diff_ok = 0;
static int g_diff_fail = 0;

static bool run_swiftc_typecheck(const char *src) {
    char tmpl[] = "/tmp/w25d_probe_XXXXXX.swift";
    int fd = mkstemps(tmpl, 6);
    if (fd < 0) return false;
    const char *hdr = "import Foundation\nimport CoreGraphics\n";
    (void)write(fd, hdr, strlen(hdr));
    (void)write(fd, src, strlen(src));
    (void)write(fd, "\n", 1);
    close(fd);

    char cmd[512];
    snprintf(cmd, sizeof(cmd), "xcrun swiftc -emit-sil %s -o /dev/null >/dev/null 2>&1", tmpl);
    int st = system(cmd);
    unlink(tmpl);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

static bool run_probe(const Probe *p, bool do_swiftc) {
    Arena arena;
    arena_init(&arena, 65536);
    ParseResult pr;
    memset(&pr, 0, sizeof(pr));
    SourceFile *sf = parse_source_file(&arena, p->src, (uint32_t)strlen(p->src), &pr);
    if (!sf || !pr.ok) {
        fprintf(stderr, "[FAIL] %s: parse error at %u:%u: %s\n",
                p->name, pr.first_error.loc.line, pr.first_error.loc.col,
                pr.first_error.msg ? pr.first_error.msg : "?");
        arena_free(&arena);
        g_fail++;
        return false;
    }

    TcContext *ctx = tc_create(NULL);
    TcResult res;
    memset(&res, 0, sizeof(res));
    bool ok = tc_check_file(ctx, sf, &res);

    bool type_ok = true;
    char actual[128] = "<absent>";
    if (ok && p->expect_var && p->expect_type) {
        TcType *ty = tc_lookup_global_type(ctx, p->expect_var);
        if (ty) tc_format_type(ctx, ty, actual, sizeof(actual));
        if (strcmp(actual, p->expect_type) != 0) type_ok = false;
    }

    bool local_pass = (ok == p->expect_ok) && (res.ok == p->expect_ok) && type_ok;
    if (!local_pass) {
        fprintf(stderr, "[FAIL] %s: tc_ok=%d (expected %d)", p->name, ok ? 1 : 0, p->expect_ok ? 1 : 0);
        if (!type_ok) fprintf(stderr, ", type=%s (expected %s)", actual, p->expect_type);
        fprintf(stderr, "\n");
        if (ok != p->expect_ok) tc_print_diags(ctx, stderr);
        g_fail++;
    } else {
        g_pass++;
    }

    if (do_swiftc) {
        bool sw_ok = run_swiftc_typecheck(p->src);
        if (sw_ok != ok) {
            fprintf(stderr, "[DIFF] %s: swiftc_ok=%d vs tc_ok=%d (expect_ok=%d)\n",
                    p->name, sw_ok ? 1 : 0, ok ? 1 : 0, p->expect_ok ? 1 : 0);
            g_diff_fail++;
        } else {
            g_diff_ok++;
        }
    }

    tc_destroy(ctx);
    arena_free(&arena);
    return local_pass;
}

static const Probe kProbes[] = {
    /* --- Category A: Implicit integer-literal coercion to CGFloat/Double/Float --- */
    { "cg_assign_int", "let x: CGFloat = 12", true, "x", "CGFloat" },
    { "double_assign_int", "let x: Double = 12", true, "x", "Double" },
    { "float_assign_int", "let x: Float = 12", true, "x", "Float" },
    { "cg_sub_int_lit", "let a: CGFloat = 10\nlet x = a - 1", true, "x", "CGFloat" },
    { "int_lit_sub_cg", "let a: CGFloat = 10\nlet x = 1 - a", true, "x", "CGFloat" },
    { "cg_add_compound_int", "let a: CGFloat = 10\nlet x = a + (2 * 3)", true, "x", "CGFloat" },
    { "cg_compound_int_sub", "let a: CGFloat = 10\nlet x = (2 * 3) - a", true, "x", "CGFloat" },
    { "cg_assign_expr", "let x: CGFloat = 1 + 2 * 3", true, "x", "CGFloat" },
    { "float_sub_int_lit", "let f: Float = 5.0\nlet x = f - 1", true, "x", "Float" },
    { "float_add_compound", "let f: Float = 5.0\nlet x = f + (2 * 3)", true, "x", "Float" },
    { "cg_call_int_lit", "func take(_ c: CGFloat) -> CGFloat { c }\nlet x = take(12)", true, "x", "CGFloat" },
    { "cg_call_compound", "func take(_ c: CGFloat) -> CGFloat { c }\nlet x = take(1 + 2 * 3)", true, "x", "CGFloat" },
    { "cg_double_sub", "let a: CGFloat = 10\nlet d: Double = 2.0\nlet x = a - d", true, "x", "Double" },
    { "cg_double_cmp", "let a: CGFloat = 10\nlet d: Double = 2.0\nlet x = a < d", true, "x", "Bool" },
    { "cg_compound_assign", "var a: CGFloat = 10\na -= 1 + 2", true, NULL, NULL },
    { "cg_typealias_sub", "typealias Scalar = CGFloat\nlet s: Scalar = 12\nlet x = s - 1", true, "x", "CGFloat" },
    { "cg_abs", "let a: CGFloat = -5\nlet x = abs(a)", true, "x", "CGFloat" },
    { "cg_generic_fp", "func scale<T: FloatingPoint>(_ x: T) -> T { x }\nlet y: CGFloat = scale(2)", true, "y", "CGFloat" },
    { "cg_sub_int_var_err", "let a: CGFloat = 10\nlet n: Int = 1\nlet x = a - n", false, NULL, NULL },
    { "float_sub_double_err", "let f: Float = 1\nlet d: Double = 2\nlet x = f - d", false, NULL, NULL },
    { "int_to_cg_call_err", "func take(_ c: CGFloat) -> CGFloat { c }\nlet n: Int = 3\nlet x = take(n)", false, NULL, NULL },

    /* --- Category B: Chained implicit member lookups --- */
    { "color_red_opacity",
      "struct Color { static let red = Color()\nfunc opacity(_ a: Double) -> Color { self } }\n"
      "let x: Color = .red.opacity(0.5)", true, "x", "Color" },
    { "color_red_opacity_int",
      "struct Color { static let red = Color()\nfunc opacity(_ a: Double) -> Color { self } }\n"
      "let x: Color = .red.opacity(1)", true, "x", "Color" },
    { "color_red_opacity_opt",
      "struct Color { static let red = Color()\nfunc opacity(_ a: Double) -> Color { self } }\n"
      "let x: Color? = .red.opacity(0.5)", true, "x", "Color?" },
    { "color_triple_chain",
      "struct Color { static let red = Color()\nfunc opacity(_ a: Double) -> Color { self } }\n"
      "let x: Color = .red.opacity(0.5).opacity(0.2)", true, "x", "Color" },
    { "font_system_bold",
      "struct Font { static let system = Font()\nfunc bold() -> Font { self } }\n"
      "let x: Font = .system.bold()", true, "x", "Font" },
    { "font_system_call_bold_italic",
      "struct Font { enum Weight { case bold }\n"
      "static func system(size: CGFloat, weight: Weight) -> Font { Font() }\n"
      "func italic() -> Font { self } }\n"
      "let x: Font = .system(size: 16, weight: .bold).italic()", true, "x", "Font" },
    { "font_system_opt",
      "struct Font { enum Weight { case bold }\n"
      "static func system(size: CGFloat, weight: Weight) -> Font { Font() }\n"
      "func italic() -> Font { self } }\n"
      "let x: Font? = .system(size: 16, weight: .bold).italic()", true, "x", "Font?" },
    { "alignment_leading",
      "struct Alignment { static let leading = Alignment() }\n"
      "let x: Alignment = .leading", true, "x", "Alignment" },
    { "alignment_leading_opt",
      "struct Alignment { static let leading = Alignment() }\n"
      "let x: Alignment? = .leading", true, "x", "Alignment?" },
    { "hetero_builder_chain",
      "struct Builder { func build() -> Target { Target() } }\n"
      "struct Target { static func make(_ n: Int) -> Builder { Builder() } }\n"
      "let x: Target = .make(3).build()", true, "x", "Target" },
    { "proto_chain_diff_concrete",
      "protocol Style {}\n"
      "struct Bright<S: Style>: Style {}\n"
      "struct Solid: Style { func brighter() -> Bright<Solid> { Bright<Solid>() } }\n"
      "extension Style where Self == Solid { static func solid(_ n: Int) -> Solid { Solid() } }\n"
      "func bg<S: Style>(_ s: S) -> S { s }\n"
      "let x = bg(.solid(4).brighter())", true, "x", "Bright<Solid>" },
    { "chain_bad_member_err",
      "struct Color { static let red = Color() }\n"
      "let x: Color = .red.nope()", false, NULL, NULL },
    { "chain_no_context_err",
      "let x = .red.opacity(0.5)", false, NULL, NULL },
    { "chain_wrong_result_err",
      "struct Builder { func build() -> Int { 1 } }\n"
      "struct Target { static func make() -> Builder { Builder() } }\n"
      "let x: Target = .make().build()", false, NULL, NULL },

    /* --- Category C: Generic method-call inference & where-clause substitution --- */
    { "items_map_id",
      "struct Item { let id: Int }\n"
      "let items = [Item(id: 1), Item(id: 2)]\n"
      "let x = items.map { $0.id }", true, "x", "[Int]" },
    { "items_map_keypath",
      "struct Item { let id: String }\n"
      "let items = [Item(id: \"a\")]\n"
      "let x = items.map(\\.id)", true, "x", "[String]" },
    { "dict_values_sorted",
      "let d = [\"a\": 3, \"b\": 1]\nlet x = d.values.sorted()", true, "x", "[Int]" },
    { "dict_keys_sorted",
      "let d = [\"b\": 2, \"a\": 1]\nlet x = d.keys.sorted()", true, "x", "[String]" },
    { "dict_values_filter_sorted",
      "let d = [\"a\": 3, \"b\": 1]\nlet x = d.values.filter { $0 > 1 }.sorted()", true, "x", "[Int]" },
    { "range_map", "let x = (0..<5).map { $0 * 2 }", true, "x", "[Int]" },
    { "closed_range_reduce", "let x = (1...5).reduce(0, +)", true, "x", "Int" },
    { "set_sorted", "let s: Set<Int> = [3, 1, 2]\nlet x = s.sorted()", true, "x", "[Int]" },
    { "generic_seq_where_elem",
      "struct Item { let id: Int }\n"
      "func ids<S: Sequence>(_ items: S) -> [Int] where S.Element == Item { items.map { $0.id } }\n"
      "let x = ids([Item(id: 7)])", true, "x", "[Int]" },
    { "generic_where_numeric_add",
      "func add<T: Numeric>(_ a: T, _ b: T) -> T { a + b }\n"
      "let x = add(1, 2)", true, "x", "Int" },
    { "generic_where_comparable_lt",
      "func isLess<T: Comparable>(_ a: T, _ b: T) -> Bool { a < b }\n"
      "let x = isLess(1, 2)", true, "x", "Bool" },
    { "ext_where_same_type",
      "struct Box<T> { let v: T }\n"
      "extension Box where T == Int { func doubled() -> Int { v * 2 } }\n"
      "let x = Box(v: 3).doubled()", true, "x", "Int" },
    { "ext_where_conforms",
      "struct Box<T> { let v: T }\n"
      "extension Box where T: Comparable { func lt(_ o: T) -> Bool { v < o } }\n"
      "let x = Box(v: 3).lt(5)", true, "x", "Bool" },
    { "generic_method_multi_param",
      "struct Box<T> { let v: T\nfunc pair<U>(_ u: U) -> (T, U) { (v, u) } }\n"
      "let x = Box(v: 1).pair(\"hi\")", true, "x", "(Int, String)" },
    { "ext_where_mismatch_err",
      "struct Box<T> { let v: T }\n"
      "extension Box where T == Int { func doubled() -> Int { v * 2 } }\n"
      "let x = Box(v: \"hi\").doubled()", false, NULL, NULL },
    { "generic_unconstrained_lt_err",
      "func isLess<T>(_ a: T, _ b: T) -> Bool { a < b }", false, NULL, NULL },

    /* --- Category D: Trailing-closure multi-statement return + operator overloads --- */
    { "ms_map_let_return",
      "let xs = [1, 2, 3]\nlet x = xs.map { let y = $0 * 2\nreturn y + 1 }", true, "x", "[Int]" },
    { "ms_map_if_return",
      "let xs = [1, 2, 3]\nlet x = xs.map { let y = $0\nif y > 1 { return y * 2 } else { return 0 } }", true, "x", "[Int]" },
    { "ms_compactmap_guard_nil",
      "let xs = [\"1\", \"x\"]\nlet x: [Int] = xs.compactMap { s in guard let n = Int(s) else { return nil }\nreturn n * 2 }", true, "x", "[Int]" },
    { "ms_compactmap_guard_annot",
      "let xs = [\"1\", \"x\"]\nlet x = xs.compactMap { s -> Int? in guard let n = Int(s) else { return nil }\nreturn n * 2 }", true, "x", "[Int]" },
    { "ms_compactmap_return_then_nil",
      "let xs = [1, 2, 3]\nlet x = xs.compactMap { if $0 > 1 { return $0 }\nreturn nil }", true, "x", "[Int]" },
    { "ms_compactmap_ctx_nil_first",
      "let xs = [1, 2, 3]\nlet x: [Int] = xs.compactMap { if $0 > 1 { return nil }\nreturn $0 }", true, "x", "[Int]" },
    { "ms_map_mixed_lit_cg",
      "let cg: CGFloat = 2\nlet x: [CGFloat] = [1, 2].map { if $0 > 1 { return 0 }\nreturn cg }", true, "x", "[CGFloat]" },
    { "ms_closure_void_foreach",
      "let xs = [1, 2]\nvar sum = 0\nxs.forEach { let y = $0 * 2\nsum += y }", true, NULL, NULL },
    { "ms_map_void_warn_ok",
      "let xs = [1, 2]\nlet x = xs.map { let y = $0 * 2\ny + 1 }", true, NULL, NULL },
    { "ms_map_missing_return_err",
      "let xs = [1, 2]\nlet x: [Int] = xs.map { let y = $0 * 2\n_ = y }", false, NULL, NULL },
    { "ms_map_mismatch_return_err",
      "let xs = [1, 2]\nlet x: [Int] = xs.map { if $0 > 1 { return \"a\" }\nreturn 1 }", false, NULL, NULL },
    { "op_vec_add_mul",
      "struct Vec2 {\n"
      "var x: Double\nvar y: Double\n"
      "static func +(l: Vec2, r: Vec2) -> Vec2 { Vec2(x: l.x + r.x, y: l.y + r.y) }\n"
      "static func -(l: Vec2, r: Vec2) -> Vec2 { Vec2(x: l.x - r.x, y: l.y - r.y) }\n"
      "static func *(l: Vec2, r: Double) -> Vec2 { Vec2(x: l.x * r, y: l.y * r) }\n"
      "static func *(l: Double, r: Vec2) -> Vec2 { Vec2(x: l * r.x, y: l * r.y) }\n"
      "}\n"
      "let v = Vec2(x: 1, y: 2)\nlet x = (v * 2) + (3 * v) - v", true, "x", "Vec2" },
    { "op_vec_reduce_plus",
      "struct Vec2 {\n"
      "var x: Double\nvar y: Double\n"
      "static let zero = Vec2(x: 0, y: 0)\n"
      "static func +(l: Vec2, r: Vec2) -> Vec2 { Vec2(x: l.x + r.x, y: l.y + r.y) }\n"
      "}\n"
      "let v = Vec2(x: 1, y: 2)\nlet x = [v].reduce(.zero, +)", true, "x", "Vec2" },
    { "op_free_add_mixed",
      "struct Meter { let v: Double }\n"
      "func +(l: Meter, r: Double) -> Meter { Meter(v: l.v + r) }\n"
      "let x = Meter(v: 1) + 2", true, "x", "Meter" },
    { "op_custom_eq_mixed",
      "struct Box { let n: Int\nstatic func ==(l: Box, r: Int) -> Bool { l.n == r } }\n"
      "let x = Box(n: 3) == 3", true, "x", "Bool" },
    { "op_custom_lt_comparable",
      "struct Ver: Comparable { let n: Int\nstatic func <(l: Ver, r: Ver) -> Bool { l.n < r.n } }\n"
      "let a = Ver(n: 1)\nlet b = Ver(n: 2)\nlet x = a < b", true, "x", "Bool" },
    { "op_custom_sorted_bare_lt",
      "struct Ver: Comparable { let n: Int\nstatic func <(l: Ver, r: Ver) -> Bool { l.n < r.n } }\n"
      "let a = Ver(n: 1)\nlet b = Ver(n: 2)\nlet x = [a, b].sorted(by: <)", true, "x", "[Ver]" },
    { "op_patmatch_closed_range", "let x = (0...10) ~= 5", true, "x", "Bool" },
    { "op_patmatch_half_range", "let x = (0..<10) ~= 5", true, "x", "Bool" },
    { "op_patmatch_cg_range", "let cg: CGFloat = 10\nlet x = (0...cg) ~= 3", true, "x", "Bool" },
    { "op_patmatch_custom",
      "struct Even {}\nfunc ~=(p: Even, v: Int) -> Bool { v % 2 == 0 }\n"
      "let x = Even() ~= 4", true, "x", "Bool" },
    { "op_patmatch_equatable", "let x = 5 ~= 5", true, "x", "Bool" },
    { "op_patmatch_mismatch_err", "let x = (0...10) ~= \"hi\"", false, NULL, NULL },
    { "op_vec_bad_rhs_err",
      "struct Vec2 { var x: Double\nstatic func +(l: Vec2, r: Vec2) -> Vec2 { l } }\n"
      "let x = Vec2(x: 1) + \"hi\"", false, NULL, NULL },
};

int main(int argc, char **argv) {
    bool do_swiftc = true;
    if (argc > 1 && strcmp(argv[1], "--no-swiftc") == 0) do_swiftc = false;
    size_t n = sizeof(kProbes) / sizeof(kProbes[0]);
    for (size_t i = 0; i < n; i++) {
        (void)run_probe(&kProbes[i], do_swiftc);
    }
    printf("wave25d: %d/%zu passed (%d failed)", g_pass, n, g_fail);
    if (do_swiftc) {
        printf(", swiftc-diff %d/%zu match (%d mismatch)", g_diff_ok, n, g_diff_fail);
    }
    printf("\n");
    return (g_fail > 0 || (do_swiftc && g_diff_fail > 0)) ? 1 : 0;
}
