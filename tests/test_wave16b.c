/*
 * test_wave16b.c — Verification suite for Wave-16B:
 *   1. Tier-2 soundness guards (~Copyable consuming/borrowing/init/multi-field,
 *      custom class deinit bodies, [K: Any] dictionaries) while preserving
 *      single-field ~Copyable value deinit emission.
 *   2. False 'let' constant fixes (willSet/didSet observers, static var vs
 *      instance let, instance var shadowing global let, genuine let rejection).
 *   3. Swift 6.4.4 ABI type resolution (including UInt64 shadowing fix,
 *      ContinuousClock.Instant, Task, Optional<URL/Data/closure/tuple>),
 *      cross-file typealias chains, owner-scoped typealias priority, and
 *      sema_write_rapidmod round-trip integrity.
 */
#include "../src/sema.h"
#include "../sdk/rapidmod.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, fmt, ...) do { \
    if (cond) { \
        g_pass++; \
    } else { \
        fprintf(stderr, "[FAIL] %s:%d: " fmt "\n", __FILE__, __LINE__, ##__VA_ARGS__); \
        g_fail++; \
    } \
} while (0)

static void write_file(const char *path, const char *txt) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(2); }
    fwrite(txt, 1, strlen(txt), f);
    fclose(f);
}

static bool has_diag_substr(const SemaContext *ctx, const char *needle) {
    for (size_t i = 0; i < ctx->diag_count; i++) {
        if (ctx->diags[i].message && strstr(ctx->diags[i].message, needle))
            return true;
    }
    return false;
}

static int run_cmd_capture(const char *cmd, char *out, size_t cap) {
    FILE *fp = popen(cmd, "r");
    if (!fp) return -1;
    size_t n = 0;
    while (n + 1 < cap) {
        size_t r = fread(out + n, 1, cap - 1 - n, fp);
        if (r == 0) break;
        n += r;
    }
    out[n] = '\0';
    int st = pclose(fp);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void test_soundness_guards(const char *sdk_path) {
    /* 1a. Single-field ~Copyable with deinit MUST still compile & run identically */
    const char *p_ok = "/tmp/w16b_nc_ok.swift";
    const char *o_ok = "/tmp/w16b_nc_ok.o";
    const char *e_ok = "/tmp/w16b_nc_ok";
    unlink(o_ok); unlink(e_ok);
    write_file(p_ok,
        "struct Token: ~Copyable {\n"
        "    var id: Int\n"
        "    deinit { print(\"bye\") }\n"
        "}\n"
        "func scope() {\n"
        "    let t = Token(id: 1)\n"
        "    print(t.id)\n"
        "}\n"
        "scope()\n");
    {
        SemaOptions opts;
        memset(&opts, 0, sizeof(opts));
        opts.module_name = "W16BNcOk";
        opts.target = SEMA_TARGET_MACOS;
        opts.script_mode = true;
        opts.sdk_table_path = sdk_path;
        SemaContext ctx;
        sema_init(&ctx, &opts);
        const char *ins[1] = { p_ok };
        bool ok = sema_load_inputs(&ctx, ins, 1) && sema_resolve(&ctx);
        char reason[256] = {0};
        if (ok) ok = sema_emit_file(&ctx, 0, o_ok, reason, sizeof(reason));
        CHECK(ok, "single-field ~Copyable should emit cleanly, got: %s", reason);
        sema_free(&ctx);
        if (ok) {
            const char *ld_bin = getenv("RAPID_LD");
            const char *symmap = getenv("RAPID_MACOS_SYMMAP");
            if (!ld_bin || !ld_bin[0]) ld_bin = "linker/rapid-ld";
            if (!symmap || !symmap[0]) symmap = "linker/macos_symmap.bin";
            char out[1024], cmd[512];
            snprintf(cmd, sizeof(cmd),
                     "%s --platform macos --symmap %s -o %s %s 2>&1",
                     ld_bin, symmap, e_ok, o_ok);
            int lrc = run_cmd_capture(cmd, out, sizeof(out));
            CHECK(lrc == 0, "link w16b_nc_ok failed: %s", out);
            if (lrc == 0) {
                snprintf(cmd, sizeof(cmd), "timeout 5 %s 2>&1", e_ok);
                int rrc = run_cmd_capture(cmd, out, sizeof(out));
                CHECK(rrc == 0 && strstr(out, "bye\n") != NULL,
                      "w16b_nc_ok did not emit deinit rc=%d out=[%s]", rrc, out);
            }
        }
    }

    /* 1b. ~Copyable with consuming/borrowing, custom init, or multiple fields MUST fall back cleanly */
    struct {
        const char *name;
        const char *src;
        const char *expect_substr;
    } rejects[] = {
        {
            "nc_consuming",
            "struct B: ~Copyable {\n"
            "    var v: Int\n"
            "    deinit { print(\"d\") }\n"
            "}\n"
            "func take(_ b: consuming B) { print(b.v) }\n"
            "take(B(v: 1))\n",
            "noncopyable"
        },
        {
            "nc_custom_init",
            "struct A: ~Copyable {\n"
            "    var age: Int\n"
            "    init(age: Int) { self.age = age }\n"
            "    deinit { print(\"d\") }\n"
            "}\n"
            "let a = A(age: 5)\n",
            "noncopyable"
        },
        {
            "nc_multifield",
            "struct M: ~Copyable {\n"
            "    var a: Int\n"
            "    var b: Int\n"
            "    deinit { print(\"d\") }\n"
            "}\n"
            "let m = M(a: 1, b: 2)\n",
            "noncopyable"
        },
        {
            "class_deinit_direct",
            "class C {\n"
            "    deinit { print(\"boom\") }\n"
            "}\n"
            "let c = C()\n",
            "class deinit"
        },
        {
            "class_deinit_inherited",
            "class Base {\n"
            "    deinit { print(\"base\") }\n"
            "}\n"
            "class Sub: Base {}\n"
            "let s = Sub()\n",
            "class deinit"
        },
        {
            "dict_of_any",
            "var d: [String: Any] = [\"k\": 123]\n"
            "print(d)\n",
            "Any/existential"
        },
    };
    for (size_t i = 0; i < sizeof(rejects) / sizeof(rejects[0]); i++) {
        char sp[128], op[128];
        snprintf(sp, sizeof(sp), "/tmp/w16b_rej_%s.swift", rejects[i].name);
        snprintf(op, sizeof(op), "/tmp/w16b_rej_%s.o", rejects[i].name);
        unlink(op);
        write_file(sp, rejects[i].src);
        SemaOptions opts;
        memset(&opts, 0, sizeof(opts));
        opts.module_name = "W16BRej";
        opts.target = SEMA_TARGET_MACOS;
        opts.script_mode = true;
        opts.sdk_table_path = sdk_path;
        SemaContext ctx;
        sema_init(&ctx, &opts);
        const char *ins[1] = { sp };
        bool ok = sema_load_inputs(&ctx, ins, 1) && sema_resolve(&ctx);
        char reason[256] = {0};
        if (ok) ok = sema_emit_file(&ctx, 0, op, reason, sizeof(reason));
        CHECK(!ok && strstr(reason, rejects[i].expect_substr) != NULL,
              "%s expected fallback containing '%s', got ok=%d reason='%s'",
              rejects[i].name, rejects[i].expect_substr, (int)ok, reason);
        sema_free(&ctx);
    }
}

static void test_false_let_fixes(const char *sdk_path) {
    struct {
        const char *name;
        const char *src;
        const char *expect_err; /* NULL means NO error expected */
    } cases[] = {
        {
            "willset_didset_mutable",
            "struct Observed {\n"
            "    var value: Int = 0 {\n"
            "        willSet { let _ = newValue }\n"
            "        didSet { let _ = oldValue }\n"
            "    }\n"
            "}\n"
            "func f() {\n"
            "    var o = Observed()\n"
            "    o.value = 42\n"
            "}\n",
            NULL
        },
        {
            "static_var_vs_instance_let",
            "struct MixedStatic {\n"
            "    static var count: Int = 0\n"
            "    let count: Int = 1\n"
            "    static func bump() { count = 5 }\n"
            "}\n"
            "func f() {\n"
            "    MixedStatic.count = 5\n"
            "}\n",
            NULL
        },
        {
            "instance_var_shadows_global_let",
            "let globalVal: Int = 10\n"
            "struct Shadow {\n"
            "    var globalVal: Int = 0\n"
            "    mutating func update() {\n"
            "        globalVal = 20\n"
            "        self.globalVal = 30\n"
            "    }\n"
            "}\n",
            NULL
        },
        {
            "reject_local_let_assign",
            "func f() { let x = 1; x = 2 }\n",
            "is a 'let' constant"
        },
        {
            "reject_instance_let_assign",
            "struct S {\n"
            "    let x: Int = 0\n"
            "    mutating func bad() { self.x = 2 }\n"
            "}\n",
            "is a 'let' constant"
        },
        {
            "reject_static_let_assign",
            "struct S {\n"
            "    static let x: Int = 0\n"
            "    var x: Int = 1\n"
            "    static func bad() { x = 2 }\n"
            "}\n"
            "extension S {}\n",
            "is a 'let' constant"
        },
        {
            "reject_let_struct_member_assign",
            "struct S { var x: Int = 0 }\n"
            "func f() { let s = S(); s.x = 2 }\n",
            "is a 'let' constant"
        },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char sp[128];
        snprintf(sp, sizeof(sp), "/tmp/w16b_let_%s.swift", cases[i].name);
        write_file(sp, cases[i].src);
        SemaOptions opts;
        memset(&opts, 0, sizeof(opts));
        opts.module_name = "W16BLet";
        opts.target = SEMA_TARGET_IOS_SIM;
        opts.sdk_table_path = sdk_path;
        SemaContext ctx;
        sema_init(&ctx, &opts);
        const char *ins[1] = { sp };
        bool ok = sema_load_inputs(&ctx, ins, 1) && sema_resolve(&ctx);
        CHECK(ok, "%s failed load/resolve", cases[i].name);
        if (cases[i].expect_err == NULL) {
            CHECK(!ctx.has_errors && ctx.diag_count == 0,
                  "%s unexpected diag: %s",
                  cases[i].name, ctx.diag_count ? ctx.diags[0].message : "none");
        } else {
            CHECK(has_diag_substr(&ctx, cases[i].expect_err),
                  "%s missing expected diag '%s' (count=%zu)",
                  cases[i].name, cases[i].expect_err, ctx.diag_count);
        }
        sema_free(&ctx);
    }
}

static void test_types_aliases_and_rapidmod(const char *sdk_path) {
    const char *pa = "/tmp/w16b_alias_a.swift";
    const char *pb = "/tmp/w16b_alias_b.swift";
    const char *pc = "/tmp/w16b_types_c.swift";
    const char *rmod_path = "/tmp/w16b_out.rapidmod";
    unlink(rmod_path);

    write_file(pa,
        "import Foundation\n"
        "public typealias MyTime = TimeInterval\n"
        "public typealias GlobalID = Int\n");
    write_file(pb,
        "public typealias ChainTime = MyTime\n");
    write_file(pc,
        "import Foundation\n"
        "import CoreGraphics\n"
        "import UIKit\n"
        "import SwiftUI\n"
        "public struct MegaModel {\n"
        "    public typealias GlobalID = String\n"
        "    public let scopedID: GlobalID\n"
        "    public let t: ChainTime\n"
        "    public let u64: UInt64\n"
        "    public let u32: UInt32\n"
        "    public let u16: UInt16\n"
        "    public let u8: UInt8\n"
        "    public let i64: Int64\n"
        "    public let i32: Int32\n"
        "    public let i16: Int16\n"
        "    public let i8: Int8\n"
        "    public let u: UInt\n"
        "    public let f: Float\n"
        "    public let f32: Float32\n"
        "    public let f64: Float64\n"
        "    public let ch: Character\n"
        "    public let data: Data\n"
        "    public let url: URL?\n"
        "    public let date: Date\n"
        "    public let uuid: UUID\n"
        "    public let dec: Decimal\n"
        "    public let rng: Range<Int>\n"
        "    public let crng: ClosedRange<Int>\n"
        "    public let ip: IndexPath\n"
        "    public let vec: CGVector\n"
        "    public let xform: CGAffineTransform\n"
        "    public let uiInsets: UIEdgeInsets\n"
        "    public let nsRange: NSRange\n"
        "    public let dirInsets: NSDirectionalEdgeInsets\n"
        "    public let swInsets: EdgeInsets\n"
        "    public let color: Color\n"
        "    public let font: Font\n"
        "    public let up: UnitPoint\n"
        "    public let al: Alignment\n"
        "    public let ang: Angle\n"
        "    public let inst: ContinuousClock.Instant\n"
        "    public let task: Task<Void, Never>?\n"
        "    public let locKey: LocalizedStringKey\n"
        "    public let cb: () -> Void\n"
        "    public let optCb: ((Int) -> Bool)?\n"
        "    public let tup: (String, Int)?\n"
        "}\n");

    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "W16BMega";
    opts.target = SEMA_TARGET_IOS_SIM;
    opts.sdk_table_path = sdk_path;
    opts.emit_rapidmod_path = rmod_path;
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *ins[3] = { pa, pb, pc };
    bool ok = sema_load_inputs(&ctx, ins, 3) && sema_resolve(&ctx);
    CHECK(ok, "MegaModel resolve/emit_rapidmod failed");
    const SemaDecl *md = sema_find_decl(&ctx, "MegaModel");
    CHECK(md != NULL && md->layout_ok, "MegaModel layout_ok failed");
    if (md) {
        for (size_t i = 0; i < md->field_count; i++) {
            const SemaField *f = &md->fields[i];
            CHECK(f->type.resolved, "field %s unresolved (name=%s)", f->name, f->type.name ? f->type.name : "null");
            if (strcmp(f->name, "scopedID") == 0) {
                CHECK(f->type.kind == SEMA_TY_STRING, "owner typealias GlobalID should shadow global Int->String, got kind=%d", (int)f->type.kind);
            }
            if (strcmp(f->name, "t") == 0) {
                CHECK(f->type.kind == SEMA_TY_DOUBLE && f->type.size == 8, "ChainTime should resolve to Double(8), got kind=%d size=%u", (int)f->type.kind, f->type.size);
            }
            if (strcmp(f->name, "u64") == 0) {
                CHECK(f->type.resolved && f->type.size == 8 && f->type.align == 8, "UInt64 should be 8/8, got %u/%u", f->type.size, f->type.align);
            }
            if (strcmp(f->name, "inst") == 0) {
                CHECK(f->type.resolved && f->type.size == 16, "ContinuousClock.Instant should be 16, got %u", f->type.size);
            }
            if (strcmp(f->name, "task") == 0) {
                CHECK(f->type.resolved && f->type.size == 8, "Task? should be 8, got %u", f->type.size);
            }
        }
    }
    sema_free(&ctx);

    RMod *rm = rmod_open(rmod_path);
    CHECK(rm != NULL, "rmod_open(%s) failed", rmod_path);
    if (rm) {
        const RModStruct *rs = NULL;
        for (uint32_t i = 0; i < rm->hdr->nstructs; i++) {
            const char *sn = rmod_str(rm, rm->structs[i].name_off);
            if (sn && strcmp(sn, "MegaModel") == 0) { rs = &rm->structs[i]; break; }
        }
        CHECK(rs != NULL && rs->field_count >= 35, "rapidmod MegaModel missing or truncated (nf=%u)", rs ? rs->field_count : 0u);
        rmod_close(rm);
    }
}

int main(void) {
    const char *sdk_path = "sdk/ios_sim_swift_sdk_full.bin";
    test_soundness_guards(sdk_path);
    test_false_let_fixes(sdk_path);
    test_types_aliases_and_rapidmod(sdk_path);
    printf("SUMMARY: pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
