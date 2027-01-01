/* Wave 29B: SwiftUI lowering checked against the reference compiler.
 *
 * Live cases: the views are compiled by the lowering and by swiftc, each is linked
 * with the same host program, and both must print the same text at -Onone and -O.
 * Proof: every form that swiftui_file_is_proven accepts is one of these cases.
 * Reject cases: the file must be refused so that swiftc builds it. */
#include "parser.h"
#include "swiftui_dsl.h"
#include "swiftui_proven.h"
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct { const char *name, *views, *defs, *types, *host; } LiveCase;
typedef struct { const char *name, *why, *src; } RejectCase;

/* defs: declarations of the views' own file that the object leaves out.
 * types: a second file of the module. */
static const LiveCase k_live[] = {
    {"text_values",
        "import SwiftUI\n"
        "struct VMember: View { let pre: Bool; let rec: Rec; var body: some View { Text(\"n=\\(rec.n) b=\\(rec.b) f=\\(rec.f) u=\\(rec.u)\") } }\n"
        "struct VName: View { let rec: Rec; var body: some View { Text(\"name=\\(rec.name) \\(rec.d) \\(rec.c)\") } }\n"
        "struct VInt: View { let k: Int; var body: some View { Text(\"k=\\(k)\") } }\n"
        "struct VSelf: View { let k: Int; let rec: Rec; var body: some View { Text(\"k=\\(self.k) \\(self.rec.n)\") } }\n"
        "struct VStr: View { let s: String; var body: some View { Text(\"s=\\(s)!\") } }\n"
        "struct VPlain: View { let s: String; var body: some View { Text(s) } }\n"
        "struct VBind: View { @Binding var s: String; @Binding var d: Double; var body: some View { Text(\"\\(s)-\\(d)\") } }\n"
        "struct VCount: View { let xs: [Int]; let ys: [Int]; var body: some View { Text(\"\\(xs.count)/\\(ys.count) items\") } }\n"
        "struct VU: View { let a: UInt; var body: some View { Text(\"\\(a)\") } }\n"
        "struct VI32: View { let a: Int32; var body: some View { Text(\"\\(a)\") } }\n"
        "struct VU8: View { let a: UInt8; var body: some View { Text(\"\\(a)\") } }\n"
        "struct VF: View { let a: Float; var body: some View { Text(\"\\(a)\") } }\n"
        "struct VCG: View { let a: CGFloat; var body: some View { Text(\"\\(a)\") } }\n"
        "struct VPlainMember: View { let rec: Rec; var body: some View { Text(rec.name) } }\n"
        "struct VUni: View { let n: Int; var body: some View { Text(\"a\\u{2022}b \\u{1F600} 100% \\(n)\\t'x'\") } }\n"
        "struct VLit: View { var body: some View { Text(\"a\\u{2022}b **bold** 100%\") } }\n"
        "struct VTern: View { let on: Bool; var body: some View { Text(on ? \"yes **b**\" : \"no\") } }\n"
        "struct VConst: View { static let name = \"constant\"; var title: String { \"help\" }; var body: some View { Text(\"\\(Self.name) \\(title)\") } }\n"
        "struct VFmt: View { let n: Int; var body: some View { Text(n, format: .number) } }\n"
        "struct VVerb: View { var body: some View { Text(verbatim: \"**v**\") } }\n"
        "struct VIf: View { let o: Int?; let s: String?; var body: some View { VStack { if let o { Text(\"o=\\(o)\") }; if let s { Text(\"s=\\(s)\") } } } }\n"
        "struct VMany: View { let a: Int; let b: Int; var body: some View { Text(\"1\\(a)2\\(b)3\\(a)4\\(b)5\\(a)6\\(b)7\") } }\n"
        "enum Tok { static let title: String = \"tok\"; static let gap: CGFloat = 4 }\n"
        "struct VTok: View { var body: some View { Text(Tok.title) } }\n"
        "struct VTokI: View { var body: some View { Text(\"t=\\(Tok.title)\") } }\n",
        "import SwiftUI\n"
        "struct Rec { var a: Int; var b: UInt8; var f: Float; var u: UInt; var n: Int; var name: String; var d: Double; var c: CGFloat; var o: String?; let e: Bool }\n",
        NULL,
        "import SwiftUI\n"
        "@testable import M\n"
        "@MainActor func show<V: View>(_ tag: String, _ v: V) { let b = v.body; if let t = b as? Text { print(tag, t._resolveText(in: EnvironmentValues())) } else { dump(b, name: tag) } }\n"
        "@MainActor func rep<V: View>(_ v: V) { for _ in 0..<50 { _ = v.body } }\n"
        "setvbuf(stdout, nil, _IONBF, 0)\n"
        "MainActor.assumeIsolated {\n"
        "let long = String(repeating: \"long\", count: 10)\n"
        "let r = Rec(a: 1, b: 7, f: 0.5, u: 99, n: 2200, name: long, d: 1.5, c: 2.25, o: nil, e: true)\n"
        "show(\"int\", VInt(k: 1234567)); show(\"str\", VStr(s: \"hi\"))\n"
        "for _ in 0..<50 { let s = long + \"x\"; rep(VStr(s: s)); rep(VPlain(s: s)); rep(VBind(s: .constant(s), d: .constant(1))); precondition(s.hasPrefix(\"long\")) }\n"
        "show(\"long\", VStr(s: long)); show(\"plain\", VPlain(s: long))\n"
        "show(\"member\", VMember(pre: true, rec: r)); show(\"name\", VName(rec: r)); show(\"self\", VSelf(k: 5, rec: r)); show(\"plainmember\", VPlainMember(rec: r))\n"
        "rep(VName(rec: r)); rep(VPlainMember(rec: r)); rep(VCount(xs: [1,2,3], ys: [1,2]))\n"
        "show(\"bind\", VBind(s: .constant(long), d: .constant(3.25)))\n"
        "show(\"count\", VCount(xs: [1,2,3], ys: [1,2])); show(\"u\", VU(a: 4_000_000_000)); show(\"i32\", VI32(a: -7)); show(\"u8\", VU8(a: 200)); show(\"f\", VF(a: 1.25)); show(\"cg\", VCG(a: 1e6))\n"
        "show(\"uni\", VUni(n: 9999)); show(\"lit\", VLit()); show(\"tern\", VTern(on: true)); show(\"tern\", VTern(on: false)); show(\"const\", VConst())\n"
        "show(\"fmt\", VFmt(n: 1234567)); show(\"tok\", VTok()); show(\"toki\", VTokI()); show(\"verb\", VVerb()); show(\"many\", VMany(a: 1000, b: -2))\n"
        "show(\"if\", VIf(o: 12345, s: long)); show(\"if\", VIf(o: nil, s: nil)); rep(VIf(o: 1, s: long))\n"
        "print(long, r.name)\n"
        "}\n"},
    {"text_in_range_loop",
        "import SwiftUI\n"
        "struct LRange: View { let k: Int; var body: some View { VStack { ForEach(0..<3) { i in Text(\"row \\(i) of \\(k)\") } } } }\n",
        NULL,
        NULL,
        "import SwiftUI\n"
        "@testable import M\n"
        "@MainActor func texts(_ tag: String, _ v: Any) {\n"
        "  func walk(_ x: Any) { if let t = x as? Text { print(tag, t._resolveText(in: EnvironmentValues())); return }\n"
        "    let m = Mirror(reflecting: x)\n"
        "    if let c = m.descendant(\"content\") as Any?, let data = m.descendant(\"data\") {\n"
        "      if let r = data as? Range<Int>, let f = c as? (Int) -> Text { for i in r { walk(f(i)) }; return }\n"
        "      if let r = data as? [String], let f = c as? (String) -> Text { for i in r { walk(f(i)) }; return }\n"
        "      }\n"
        "    for c in m.children { walk(c.value) } }\n"
        "  walk(v) }\n"
        "setvbuf(stdout, nil, _IONBF, 0)\n"
        "MainActor.assumeIsolated {\n"
        "  let names = (0..<4).map { \"a long name that needs the heap \\($0)\" }\n"
        "  texts(\"range\", LRange(k: 12345).body)\n"
        "  print(names)\n"
        "}\n"},
    {"optional_views",
        "import SwiftUI\n"
        "struct OneString: View { let a: String; var body: some View { Text(a) } }\n"
        "struct IntBool: View { let a: Int; let b: Bool; var body: some View { Text(\"\\(a)\") } }\n"
        "struct BoolString: View { let a: Bool; let b: String; var body: some View { Text(b) } }\n"
        "struct StringBool: View { let a: String; let b: Bool; var body: some View { Text(a) } }\n"
        "struct OnlyDouble: View { let a: Double; var body: some View { Text(\"\\(a)\") } }\n",
        NULL,
        NULL,
        "import SwiftUI\n"
        "@testable import M\n"
        "@inline(never) func check<V>(_ v: V) {\n"
        "  print(V.self, MemoryLayout<V>.size, MemoryLayout<V?>.size, MemoryLayout<V?\?>.size, MemoryLayout<V?\?\?>.size, MemoryLayout<[V?]>.stride)\n"
        "  let all: [V?\?\?] = [v, .some(.some(nil)), .some(nil), nil, v]\n"
        "  for x in all { switch x { case .none: print(\"nil 1\"); case .some(.none): print(\"nil 2\"); case .some(.some(.none)): print(\"nil 3\"); case .some(.some(.some(let y))): print(y) } }\n"
        "  var d: [Int: V?] = [:]; for i in 0..<20 { d[i] = .some(i % 3 == 0 ? nil : v) }; print(d.values.filter { $0 == nil }.count) }\n"
        "extension Optional { static func == (l: Self, r: _OptionalNilComparisonType) -> Bool { if case .none = l { return true }; return false } }\n"
        "setvbuf(stdout, nil, _IONBF, 0)\n"
        "MainActor.assumeIsolated {\n"
        "  check(OneString(a: \"\")); check(OneString(a: \"a string that lives on the heap\")); check(IntBool(a: 0, b: false)); check(IntBool(a: -1, b: true))\n"
        "  check(BoolString(a: true, b: \"x\")); check(StringBool(a: \"another string on the heap\", b: false)); check(OnlyDouble(a: 0))\n"
        "}\n"},
};

static const RejectCase k_reject[] = {
    {"text_member_of_unknown_type", "unresolved module",
        "import SwiftUI\n"
        "struct V: View { let r: Elsewhere; var body: some View { Text(\"n=\\(r.n)\") } }\n"},
    {"text_function_value", "string interpolation",
        "import SwiftUI\n"
        "struct V: View { let n: Int; func f() -> Int { n }; var body: some View { Text(\"n=\\(f())\") } }\n"},
    {"text_formatted_value", "string interpolation",
        "import SwiftUI\n"
        "struct V: View { let n: Double; var body: some View { Text(\"n=\\(n, specifier: \"%.2f\")\") } }\n"},
    {"text_multiline_literal", "string literal",
        "import SwiftUI\n"
        "struct V: View { var body: some View { Text(\"\"\"\n"
        "  a\n"
        "  b\n"
        "  \"\"\") } }\n"},
    {"text_raw_literal", "string literal",
        "import SwiftUI\n"
        "struct V: View { var body: some View { Text(#\"a\\n\"#) } }\n"},
};

static bool put(const char *dir, const char *name, const char *a, const char *b, const char *c) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "w");
    if (!f) return false;
    if (a) fputs(a, f);
    if (b) fputs(b, f);
    if (c) fputs(c, f);
    return fclose(f) == 0;
}

/* The object targets the iOS simulator; mark a copy as macOS so that it runs here. */
static bool retarget(const char *dir) {
    char in[512], out[512];
    snprintf(in, sizeof(in), "%s/ios.o", dir);
    snprintf(out, sizeof(out), "%s/mac.o", dir);
    FILE *f = fopen(in, "rb");
    if (!f) return false;
    static uint8_t buf[8u << 20];
    size_t n = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    if (n < 32 || n == sizeof(buf)) return false;
    uint32_t ncmds, off = 32;
    memcpy(&ncmds, buf + 16, 4);
    for (uint32_t i = 0; i < ncmds && off + 24 <= n; i++) {
        uint32_t cmd, size;
        memcpy(&cmd, buf + off, 4);
        memcpy(&size, buf + off + 4, 4);
        if (cmd == 0x32) {
            const uint32_t mac[3] = {1, 26u << 16, 26u << 16};
            memcpy(buf + off + 8, mac, sizeof(mac));
        }
        off += size;
    }
    f = fopen(out, "wb");
    if (!f) return false;
    bool ok = fwrite(buf, 1, n, f) == n;
    return fclose(f) == 0 && ok;
}

static void options(SdOptions *o, const char *module) {
    memset(o, 0, sizeof(*o));
    o->minos_ver = sd_ver(26, 0, 0);
    o->sdk_ver = sd_ver(27, 3, 0);
    o->module_name = module;
    o->emit_views = true;
    o->emit_app = true;
}

static const char k_script[] =
    "cd \"$1\" || exit 9; T=\"swiftc -target arm64-apple-macos26.0 -swift-version 5 $2\"; L='-parse-as-library -enable-testing -module-name M'\n"
    "$T -wmo $L -emit-module -emit-module-path M.swiftmodule -c M.swift T.swift -o ref.o || exit 8\n"
    "$T -wmo $L -c X.swift T.swift -o X.o || exit 8\n"
    "$T -I. -module-name H -c main.swift -o host.o || exit 8\n"
    "swiftc host.o ref.o -o ref && swiftc host.o mac.o X.o -framework SwiftUI -o ours || exit 7\n"
    "run() { perl -e 'alarm 30; exec @ARGV' ./$1 > $1.txt 2>&1; echo \"exit $?\" >> $1.txt; sed -E 's/0x[0-9a-f]+/0x/g' $1.txt > $1.cmp; }\n"
    "run ref; run ours; tail -1 ref.cmp | grep -q 'exit 0' || exit 6; diff ref.cmp ours.cmp | head -20; cmp -s ref.cmp ours.cmp || exit 5\n";

static int run_live(const LiveCase *t, const char *opt) {
    char dir[] = "/tmp/w29b.XXXXXX", src[512], obj[512], err[512] = {0}, cmd[1024];
    if (!mkdtemp(dir)) return 1;
    snprintf(src, sizeof(src), "%s/M.swift", dir);
    snprintf(obj, sizeof(obj), "%s/ios.o", dir);
    bool ok = put(dir, "M.swift", t->defs, t->views, NULL) &&
              put(dir, "X.swift", t->defs ? t->defs : "struct UnusedX_ {}\n", NULL, NULL) &&
              put(dir, "T.swift", t->types ? t->types : "struct UnusedT_ {}\n", NULL, NULL) &&
              put(dir, "main.swift", t->host, NULL, NULL) && put(dir, "run.sh", k_script, NULL, NULL);
    SdOptions o;
    options(&o, "M");
    int rc = 1;
    if (ok && !sd_compile_file_to_obj(src, obj, &o, err, sizeof(err))) {
        printf("FAIL [%s %s]: refused: %s\n", t->name, opt, err);
    } else if (ok && retarget(dir)) {
        snprintf(cmd, sizeof(cmd), "bash %s/run.sh %s %s", dir, dir, opt);
        int st = system(cmd);
        rc = WIFEXITED(st) ? WEXITSTATUS(st) : 99;
        if (rc) printf("FAIL [%s %s]: step %d\n", t->name, opt, rc);
        else printf("PASS [%s %s]\n", t->name, opt);
    }
    snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
    (void)!system(cmd);
    fflush(stdout);
    return rc;
}

/* What swiftui_file_is_proven says about a file, next to another file of its module (or NULL). */
static bool proven(const char *src, const char *other, char why[256]) {
    Arena a;
    arena_init(&a, 1 << 16);
    ParseResult r;
    const SourceFile *files[2] = {parse_source_file(&a, src, (uint32_t)strlen(src), &r), NULL};
    if (other) files[1] = parse_source_file(&a, other, (uint32_t)strlen(other), &r);
    why[0] = 0;
    bool ok = files[0] && swiftui_file_is_proven(files[0], files, other ? 2 : 1, why, 256);
    arena_free(&a);
    return ok;
}

/* ---- Forms that swiftui_file_is_proven accepts ---- */

/* properties; body; initializer arguments, one list per `|` */
typedef struct { const char *props, *body, *args; } Form;
static const Form k_forms[] = {
    {"", "Text(\"Sample 0\").font(.largeTitle)", ""},
    {"", "Text(\"Sample 1\").font(.title)", ""},
    {"", "Text(\"Sample 2\").font(.title2)", ""},
    {"", "Text(\"Sample 3\").font(.title3)", ""},
    {"", "Text(\"Sample 4\").font(.headline)", ""},
    {"", "Text(\"Sample 5\").font(.subheadline)", ""},
    {"", "Text(\"Sample 6\").font(.body)", ""},
    {"", "Text(\"Sample 7\").font(.callout)", ""},
    {"", "Text(\"Sample 8\").font(.footnote)", ""},
    {"", "Text(\"Sample 9\").font(.caption)", ""},
    {"", "Text(\"Sample 10\").font(.caption2)", ""},
    {"", "Text(\"Sample 0\").foregroundStyle(.primary)", ""},
    {"", "Text(\"Sample 1\").foregroundStyle(.secondary)", ""},
    {"", "Text(\"Sample 2\").foregroundStyle(.red)", ""},
    {"", "Text(\"Sample 3\").foregroundStyle(.blue)", ""},
    {"", "Text(\"Sample 4\").foregroundStyle(.green)", ""},
    {"", "Text(\"Sample 5\").foregroundStyle(.orange)", ""},
    {"", "Text(\"Sample 6\").foregroundStyle(.yellow)", ""},
    {"", "Text(\"a\").padding()", ""},
    {"", "Text(\"a\").padding(4)", ""},
    {"", "Text(\"a\").padding(2.5)", ""},
    {"", "Text(\"a\").opacity(0.5)", ""},
    {"", "Text(\"a\").opacity(1)", ""},
    {"", "Text(\"a\").frame(width: 80, height: 40)", ""},
    {"", "Text(\"a\").frame(width: 80.5, height: 40)", ""},
    {"", "Text(\"a\").padding().padding(3).opacity(0.25).font(.title).foregroundStyle(.red)", ""},
    {"", "Text(\"a\").font(.title).padding(8).foregroundStyle(.blue).frame(width: 90, height: 30)", ""},
    {"", "VStack { Text(\"a\"); Text(\"longer text\").font(.title) }", ""},
    {"", "VStack(spacing: 12) { Text(\"a\"); Text(\"longer text\").font(.title) }", ""},
    {"", "VStack(spacing: 0) { Text(\"a\"); Text(\"longer text\").font(.title) }", ""},
    {"", "VStack(spacing: 1.5) { Text(\"a\"); Text(\"longer text\").font(.title) }", ""},
    {"", "VStack(alignment: .leading) { Text(\"a\"); Text(\"longer text\").font(.title) }", ""},
    {"", "VStack(alignment: .center) { Text(\"a\"); Text(\"longer text\").font(.title) }", ""},
    {"", "VStack(alignment: .trailing) { Text(\"a\"); Text(\"longer text\").font(.title) }", ""},
    {"", "VStack(alignment: .leading, spacing: 7) { Text(\"a\"); Text(\"longer text\").font(.title) }", ""},
    {"", "HStack { Text(\"a\"); Text(\"longer text\").font(.title) }", ""},
    {"", "HStack(spacing: 12) { Text(\"a\"); Text(\"longer text\").font(.title) }", ""},
    {"", "HStack(spacing: 0) { Text(\"a\"); Text(\"longer text\").font(.title) }", ""},
    {"", "HStack(spacing: 1.5) { Text(\"a\"); Text(\"longer text\").font(.title) }", ""},
    {"", "HStack(alignment: .top) { Text(\"a\"); Text(\"longer text\").font(.title) }", ""},
    {"", "HStack(alignment: .center) { Text(\"a\"); Text(\"longer text\").font(.title) }", ""},
    {"", "HStack(alignment: .bottom) { Text(\"a\"); Text(\"longer text\").font(.title) }", ""},
    {"", "HStack(alignment: .top, spacing: 7) { Text(\"a\"); Text(\"longer text\").font(.title) }", ""},
    {"", "ZStack { Text(\"a\"); Text(\"bbb\") }", ""},
    {"", "VStack { Text(\"one\") }", ""},
    {"", "VStack { Spacer(); Text(\"one\"); Divider(); Spacer() }", ""},
    {"", "HStack { Image(systemName: \"star\"); Text(\"x\"); Image(systemName: \"star.fill\").font(.title).foregroundStyle(.red) }", ""},
    {"", "Image(systemName: \"globe\")", ""},
    {"", "Spacer()", ""},
    {"", "Divider().padding(3)", ""},
    {"", "VStack { HStack { Text(\"a\"); Spacer(); Text(\"b\") }.padding(); ZStack { Text(\"c\"); VStack(spacing: 2) { Text(\"d\"); Text(\"e\") }.opacity(0.5) } }.padding(5)", ""},
    {"", "VStack { Text(\"0\"); Text(\"1\"); Text(\"2\"); Text(\"3\"); Text(\"4\"); Text(\"5\"); Text(\"6\"); Text(\"7\"); Text(\"8\"); Text(\"9\") }", ""},
    {"", "VStack { Text(\"0\"); Text(\"1\"); Text(\"2\") }", ""},
    {"", "VStack { ForEach(0..<3) { i in Text(\"row \\(i)\") } }", ""},
    {"", "VStack { Text(\"h\"); ForEach(1..<4) { n in Text(\"r \\(n)\").padding(2) } }", ""},
    {"let k: Int", "HStack { ForEach(0..<2) { i in Text(\"\\(i) of \\(k)\").font(.caption) } }", "k: 1234567"},
    {"", "ForEach(0..<2) { i in Text(\"top \\(i)\") }", ""},
    {"let on: Bool", "VStack { if on { Text(\"yes\") } }", "on: true|on: false"},
    {"let on: Bool", "VStack { if on { Text(\"yes\") } else { Text(\"no\").font(.title) } }", "on: true|on: false"},
    {"let on: Bool", "if on { Text(\"yes\") } else { Text(\"no\").padding() }", "on: true|on: false"},
    {"let on: Bool", "if on { Text(\"yes\"); Divider() }", "on: true|on: false"},
    {"let on: Bool; let n: Int; let off: Bool", "VStack { Text(\"a\"); if on { if off { Text(\"both \\(n)\") } else { Text(\"on\") } } else { VStack { Text(\"x\"); if off { Text(\"off\") } } } }", "on: true, n: 5, off: true|on: true, n: 5, off: false|on: false, n: 5, off: true|on: false, n: 5, off: false"},
};

/* Views with properties of these types, in this order. */
static const char *const k_property_lists[] = {
    "Bool",
    "Double",
    "Int",
    "String",
    "Bool Double",
    "Bool Int",
    "Bool String",
    "Double Bool",
    "Double Double",
    "Double Int",
    "Double String",
    "Int Bool",
    "Int Double",
    "Int Int",
    "Int String",
    "String Bool",
    "String Double",
    "String Int",
    "String String",
    "Bool String Bool",
    "Double Double Bool",
    "Double Double Double",
    "Double Double Int",
    "Double Double String",
    "Double Int Bool",
    "Double Int Double",
    "Double Int Int",
    "Double Int String",
    "Int Double Bool",
    "Int Double Double",
    "Int Double Int",
    "Int Double String",
    "Int Int Bool",
    "Int Int Double",
    "Int Int Int",
    "Int Int String",
    "Int String Double",
    "String Bool String",
    "String String Bool",
    "String String Double",
    "String String Int",
    "String String String",
    "Bool Int Bool Int",
    "Double Double Double Double",
    "Int Int Int Int",
    "Bool Double Bool Int Bool",
    "Double Double Double Double Double",
    "Int Int Int Int Int",
    "String Int Bool Double Int",
    "Int Int Int Int Int Int Int Int",
};

/* Prints everything about a view: size, stored values, the type and value of its body, rows, and its pixels. */
static const char k_proof_host[] =
    "import SwiftUI\n"
    "@testable import M\n"
    "protocol Rows { @MainActor func rows() }\n"
    "extension ForEach: Rows where Data == Range<Int>, Content: View { @MainActor func rows() { for i in data { dump(content(i)) } } }\n"
    "@MainActor func walk(_ x: Any) { if let f = x as? any Rows { f.rows() }; for c in Mirror(reflecting: x).children { walk(c.value) } }\n"
    "@inline(never) @MainActor func show<V: View>(_ n: String, _ v: V) {\n"
    "  print(\"==\", n, MemoryLayout<V>.size, MemoryLayout<V>.stride, MemoryLayout<V>.alignment, MemoryLayout<V?>.size)\n"
    "  dump(v); let b = v.body; print(type(of: b)); dump(b); walk(b)\n"
    "  let many: [V?] = [v, nil, v]; print(many.count, many[1] == nil, many[2] != nil); dump(many[2]!)\n"
    "  let r = ImageRenderer(content: VStack { AnyView(v); v }.frame(width: 300)); r.scale = 1\n"
    "  if let i = r.cgImage, let d = i.dataProvider?.data as Data? { var h: UInt64 = 14695981039346656037; for x in d { h = (h ^ UInt64(x)) &* 1099511628211 }; print(i.width, i.height, h, Set(d).count > 1) } else { print(\"no image\") }\n"
    "}\n"
    "extension Optional where Wrapped: View { static func == (l: Self, r: _OptionalNilComparisonType) -> Bool { if case .none = l { return true }; return false } }\n"
    "setvbuf(stdout, nil, _IONBF, 0)\n";

typedef struct { char *p; size_t len, cap; } Text_;

static void add(Text_ *t, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(t->p + t->len, t->cap - t->len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= t->cap - t->len) abort();
    t->len += (size_t)n;
}

static void add_form(Text_ *src, Text_ *host, const Form *f, size_t i, bool is_public) {
    const char *pub = is_public ? "public " : "";
    add(src, "%sstruct V%zu: View {\n", pub, i);
    if (*f->props) add(src, "  %s\n", f->props);
    add(src, "  %svar body: some View {\n    %s\n  }\n}\n", pub, f->body);
    for (const char *a = f->args;; a++) {
        size_t n = strcspn(a, "|");
        add(host, "  show(\"V%zu\", V%zu(%.*s))\n", i, i, (int)n, a);
        a += n;
        if (!*a) break;
    }
}

/* `Int Bool` -> properties p0 and p1 and a body that shows both */
static void add_property_view(Text_ *src, Text_ *host, const char *types, size_t i) {
    char buf[3][1024];
    Text_ props = {buf[0], 0, sizeof(buf[0])}, body = {buf[1], 0, sizeof(buf[1])}, args = {buf[2], 0, sizeof(buf[2])};
    add(&body, "VStack { ");
    int k = 0;
    for (const char *t = types; *t; k++) {
        int n = (int)strcspn(t, " ");
        bool is_bool = *t == 'B';
        add(&props, "%slet p%d: %.*s", k ? "; " : "", k, n, t);
        add(&body, is_bool ? "%sif p%d { Text(\"b\") }" : "%sText(\"\\(p%d)\")", k ? "; " : "", k);
        add(&args, "%sp%d: ", k ? ", " : "", k);
        if (*t == 'I') add(&args, "%d", 1234567 + k);
        else if (*t == 'D') add(&args, "%d.5", k + 2);
        else if (is_bool) add(&args, "true");
        else add(&args, "\"long enough to be on the heap %d\"", k);
        t += n;
        while (*t == ' ') t++;
    }
    add(&body, " }");
    Form f = {buf[0], buf[1], buf[2]};
    add_form(src, host, &f, i, false);
}

/* 0: single forms, 1: the same as public types, 2: property lists */
static int run_proof(int part, const char *opt) {
    static char src_buf[1 << 18], host_buf[1 << 18];
    Text_ src = {src_buf, 0, sizeof(src_buf)}, host = {host_buf, 0, sizeof(host_buf)};
    add(&src, "import SwiftUI\n");
    add(&host, "%sMainActor.assumeIsolated {\n", k_proof_host);
    if (part < 2) {
        for (size_t i = 0; i < sizeof(k_forms) / sizeof(k_forms[0]); i++) add_form(&src, &host, &k_forms[i], i, part == 1);
    } else {
        for (size_t i = 0; i < sizeof(k_property_lists) / sizeof(k_property_lists[0]); i++)
            add_property_view(&src, &host, k_property_lists[i], i);
    }
    add(&host, "}\n");
    static const char *const names[] = {"proven forms", "proven forms, public", "property lists"};
    char why[256];
    if (!proven(src_buf, NULL, why)) {
        printf("FAIL [%s]: not accepted: %s\n", names[part], why);
        return 1;
    }
    const LiveCase t = {names[part], src_buf, NULL, NULL, host_buf};
    return run_live(&t, opt);
}

/* ---- Uses that must be left to the reference compiler ---- */

/* Each was, or could be, emitted as something else than was written. */
static const char *const k_not_proven[] = {
    "import SwiftUI\n"
        "struct V: View {\n"
        "  @State private var open = false\n"
        "  @State private var count = 0\n"
        "  var body: some View {\n"
        "    Button(\"Go\") { open = true; count += 1 }\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct Dot: View {\n"
        "  let color: Color\n"
        "  var body: some View { Circle().fill(color) }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  var body: some View {\n"
        "    ScrollView(.horizontal, showsIndicators: false) {\n"
        "      HStack { Text(\"A\"); Text(\"B\") }\n"
        "    }\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  let icon: String\n"
        "  var body: some View {\n"
        "    VStack { Image(\"logo\"); Image(systemName: icon) }\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct Row: View { let title: String; var body: some View { Text(title) } }\n"
        "struct V: View {\n"
        "  var body: some View {\n"
        "    ForEach(0..<3) { i in Row(title: \"Item \\(i)\") }\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct Tap: View { let onTap: () -> Void; var body: some View { Button(\"Load\", action: onTap) } }\n"
        "struct V: View {\n"
        "  @StateObject private var model = Model()\n"
        "  var body: some View { Tap(onTap: { model.load() }) }\n"
        "}\n",
    "import SwiftUI\n"
        "struct GoButton: View { let title: String; let action: () -> Void\n"
        "  var body: some View { Button(title, action: action) } }\n"
        "struct V: View { @State private var n = 0\n"
        "  var body: some View { GoButton(title: \"Go\") { n += 1 } } }\n",
    "import SwiftUI\n"
        "struct Bar: View { let height: CGFloat\n"
        "  var body: some View { Text(\"Bar\").opacity(height) } }\n"
        "struct V: View { var body: some View { Bar(height: 1) } }\n",
    "import SwiftUI\n"
        "enum Theme { static let primary = Color(\"Brand\") }\n"
        "struct V: View {\n"
        "  var body: some View { Circle().fill(Theme.primary) }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  @State private var on = false\n"
        "  var body: some View {\n"
        "    Toggle(isOn: $on) { Text(\"Wi-Fi\") }\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  @State private var v = 0.0\n"
        "  @State private var note = \"\"\n"
        "  var body: some View {\n"
        "    VStack {\n"
        "      ProgressView(\"Loading\")\n"
        "      Slider(value: $v, in: 0...10, step: 1)\n"
        "      TextField(\"Note\", text: $note, axis: .vertical)\n"
        "    }\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct Dots: View {\n"
        "  let pages: [String]\n"
        "  var body: some View {\n"
        "    HStack { ForEach(0..<pages.count, id: \\.self) { _ in Circle() } }\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  let gap: CGFloat\n"
        "  var body: some View {\n"
        "    HStack(alignment: .firstTextBaseline, spacing: gap) {\n"
        "      Text(\"12\"); Text(\"kg\")\n"
        "    }\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  @State private var open = false\n"
        "  var body: some View {\n"
        "    VStack {\n"
        "      Button(action: { open = true }, label: { Text(\"Open\") })\n"
        "      Button(\"Delete\", systemImage: \"trash\") { open = false }\n"
        "    }\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct DemoView: View {\n"
        "  @State private var count = 0\n"
        "  @State private var isOn = false\n"
        "  var body: some View {\n"
        "    Button(\"Go\") {\n"
        "      count += 1\n"
        "      isOn = true\n"
        "    }\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct DemoView: View {\n"
        "  @State private var isOn = false\n"
        "  var body: some View {\n"
        "    Text(\"Status\").foregroundStyle(isOn ? .green : .red)\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct DemoView: View {\n"
        "  let side: CGFloat\n"
        "  @State private var pressed = false\n"
        "  var body: some View {\n"
        "    Circle()\n"
        "      .frame(width: side, height: side)\n"
        "      .scaleEffect(pressed ? 0.9 : 1.0)\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct DemoView: View {\n"
        "  var body: some View {\n"
        "    Text(\"Hi\").padding([.horizontal, .top], 12)\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct DemoView: View {\n"
        "  var body: some View {\n"
        "    VStack {\n"
        "      Text(\"A\").font(.title.weight(.semibold))\n"
        "      Text(\"B\").font(.system(.title, design: .rounded))\n"
        "      Text(\"C\").font(.custom(\"Inter\", size: 30))\n"
        "    }\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct DemoView: View {\n"
        "  @State private var width: CGFloat = 0\n"
        "  @State private var total = 0\n"
        "  let step: Int\n"
        "  var body: some View {\n"
        "    VStack {\n"
        "      Button(\"Wide\") { width = 100 }\n"
        "      Button(\"Add\") { total += step }\n"
        "    }\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct DemoView: View {\n"
        "  @State private var ready = false\n"
        "  var body: some View {\n"
        "    Text(\"Hi\").task { ready = true }\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct DemoView: View {\n"
        "  @State private var shown = false\n"
        "  var body: some View {\n"
        "    VStack {\n"
        "      if shown { Text(\"Hi\").transition(.move(edge: .bottom)) }\n"
        "    }\n"
        "    .animation(.easeInOut(duration: 0.25), value: shown)\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct DemoView: View {\n"
        "  let radius: CGFloat\n"
        "  var body: some View {\n"
        "    Color.blue\n"
        "      .clipShape(RoundedRectangle(cornerRadius: radius))\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct DemoView: View {\n"
        "  var body: some View {\n"
        "    Image(systemName: \"star\").fontWeight(.bold)\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct DemoView: View {\n"
        "  let heading: String\n"
        "  var body: some View {\n"
        "    Text(\"Hi\").navigationTitle(heading)\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct DemoView: View {\n"
        "  @State private var n = 0\n"
        "  var body: some View {\n"
        "    Button(\"Save\") { n += 1 }\n"
        "      .buttonStyle(PillStyle())\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct DemoView: View {\n"
        "  @State private var ask = false\n"
        "  @State private var n = 0\n"
        "  var body: some View {\n"
        "    Text(\"Hi\")\n"
        "      .alert(\"Delete?\", isPresented: $ask) {\n"
        "        Button(\"OK\") { n = 0 }\n"
        "      } message: {\n"
        "        Text(\"This cannot be undone.\")\n"
        "      }\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct DemoView: View {\n"
        "  var body: some View {\n"
        "    Color.blue.ignoresSafeArea(edges: .bottom)\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct FruitList: View {\n"
        "    let fruits = [\"Apple\", \"Banana\", \"Cherry\"]\n"
        "    var body: some View {\n"
        "        VStack { ForEach(fruits, id: \\.self) { f in Text(f) } }\n"
        "    }\n"
        "}\n",
    "import SwiftUI\n"
        "struct TimerView: View {\n"
        "    @State private var secondsLeft: Int = 25 * 60\n"
        "    var body: some View {\n"
        "        Button(\"Reset\") { secondsLeft = 0 }\n"
        "    }\n"
        "}\n",
    "import SwiftUI\n"
        "final class CounterModel: ObservableObject { @Published var count = 0 }\n"
        "struct CounterView: View {\n"
        "    @StateObject private var model = CounterModel()\n"
        "    var body: some View { Text(\"Counter\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct LinkRow: View {\n"
        "    @Environment(\\.openURL) private var openURL\n"
        "    let title: String\n"
        "    init(title: String) { self.title = title }\n"
        "    var body: some View { Text(title) }\n"
        "}\n",
    "import SwiftUI\n"
        "enum LoadPhase { case idle; case loading; case failed(String) }\n"
        "struct LoaderView: View {\n"
        "    @State private var phase: LoadPhase = .loading\n"
        "    var body: some View { Text(\"Status\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct Track: Identifiable { let id: Int; let title: String }\n"
        "struct NowPlaying: View {\n"
        "    let track: Track?\n"
        "    var body: some View { Text(\"Now playing\") }\n"
        "}\n",
    "import SwiftUI\n"
        "enum Appearance: String { case system, light, dark }\n"
        "struct SettingsView: View {\n"
        "    @AppStorage(\"appearance\") private var appearance: Appearance = .system\n"
        "    var body: some View { Text(\"Settings\") }\n"
        "}\n",
    "import SwiftUI\n"
        "enum Keys { static let sound = \"settings.sound\" }\n"
        "struct SoundToggle: View {\n"
        "    @AppStorage(Keys.sound) private var soundOn = true\n"
        "    var body: some View { Toggle(\"Sound\", isOn: $soundOn) }\n"
        "}\n",
    "import SwiftUI\n"
        "struct LoginForm: View {\n"
        "    enum Field { case name, password }\n"
        "    @FocusState private var focused: Field?\n"
        "    @State private var name = \"\"\n"
        "    var body: some View { TextField(\"Name\", text: $name) }\n"
        "}\n",
    "import SwiftUI\n"
        "struct ScoreView: View {\n"
        "    let scores: [String: Int] = [\"Ann\": 3, \"Bob\": 5]\n"
        "    let widths: [Double] = [1.5, 2.5]\n"
        "    @State private var picked: Set<Int> = [1, 2]\n"
        "    var body: some View { Text(\"Scores\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct Chore: Identifiable { let id = UUID(); let name: String }\n"
        "struct ChoreList: View {\n"
        "    let chores = [Chore(name: \"Dishes\"), Chore(name: \"Laundry\")]\n"
        "    var body: some View {\n"
        "        List(chores) { c in Text(c.name) }\n"
        "    }\n"
        "}\n",
    "import SwiftUI\n"
        "struct Draft { var title: String; var count: Int; init(title: String = \"New\", count: Int = 1) { self.title = title; self.count = count } }\n"
        "struct DraftEditor: View {\n"
        "    @State private var draft = Draft(title: \"Hello\", count: 3)\n"
        "    var body: some View { Text(\"Editor\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct PickerRow: View {\n"
        "    @Binding var selection: Int?\n"
        "    var body: some View { Text(\"Pick\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct MainTabs: View {\n"
        "    @SceneStorage(\"selectedTab\") private var tab = 0\n"
        "    var body: some View { Text(\"Tab \\(tab)\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct CounterView: View {\n"
        "  @State private var count = 0\n"
        "  @State private var show = false\n"
        "  var body: some View {\n"
        "    Button(\"Go\") {\n"
        "      count += 1\n"
        "      show = true\n"
        "    }\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct RowView: View {\n"
        "  let title: String\n"
        "  var body: some View { Text(title) }\n"
        "}\n"
        "struct ParentView: View {\n"
        "  let name: String\n"
        "  var body: some View { RowView(title: \"Hi \\(name)\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct RowView: View {\n"
        "  let title: String\n"
        "  var subtitle: String?\n"
        "  var showsIcon = true\n"
        "  var body: some View { if showsIcon { Text(title) } else { Text(\"none\") } }\n"
        "}\n"
        "struct ParentView: View {\n"
        "  var body: some View { RowView(title: \"a\", showsIcon: false) }\n"
        "}\n",
    "import SwiftUI\n"
        "struct GaugeRow: View {\n"
        "  let value: Double\n"
        "  var body: some View { ProgressView(value: value) }\n"
        "}\n"
        "struct ParentView: View {\n"
        "  var body: some View { GaugeRow(value: 1) }\n"
        "}\n",
    "import SwiftUI\n"
        "struct PickerView: View {\n"
        "  @State private var selected: Int?\n"
        "  var body: some View {\n"
        "    if selected != nil { Text(\"picked\") } else { Text(\"none\") }\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct SettingsView: View {\n"
        "  @AppStorage(\"dark\") private var dark = false\n"
        "  var body: some View {\n"
        "    Button(\"Toggle\") { dark.toggle() }\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "final class FeedModel: ObservableObject {\n"
        "  @Published var ready = false\n"
        "}\n"
        "struct FeedView: View {\n"
        "  @StateObject private var model = FeedModel()\n"
        "  var body: some View { Text(\"feed\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct TapRow: View {\n"
        "  let onTap: () -> Void\n"
        "  var body: some View { Button(\"Tap\") { onTap() } }\n"
        "}\n"
        "struct ListScreen: View {\n"
        "  @State private var selected = 0\n"
        "  var body: some View {\n"
        "    ForEach(0..<5) { i in\n"
        "      TapRow(onTap: { selected = i })\n"
        "    }\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "final class FormModel: ObservableObject {\n"
        "  @Published var name = \"Ann\"\n"
        "}\n"
        "struct FormView: View {\n"
        "  @ObservedObject var model: FormModel\n"
        "  var body: some View { TextField(\"Name\", text: $model.name) }\n"
        "}\n",
    "import SwiftUI\n"
        "struct LimitView: View {\n"
        "  @State private var count: Int = max(3, 5)\n"
        "  let title: String = \"a\" + \"b\"\n"
        "  var body: some View { if count == 5 { Text(title) } else { Text(\"zero\") } }\n"
        "}\n",
    "import SwiftUI\n"
        "struct ZoomView: View {\n"
        "  @State private var scale: CGFloat = 1\n"
        "  let step: CGFloat\n"
        "  var body: some View {\n"
        "    VStack {\n"
        "      Button(\"Big\") { scale = 2 }\n"
        "      Button(\"More\") { scale += 0.5 }\n"
        "    }\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "import Observation\n"
        "@Observable final class CounterModel {\n"
        "  var count = 0\n"
        "  func increment() { count += 1 }\n"
        "}\n"
        "struct CounterScreen: View {\n"
        "  @State private var model = CounterModel()\n"
        "  var body: some View { Button(\"+\") { model.increment() } }\n"
        "}\n",
    "import SwiftUI\n"
        "struct RootView: View { var body: some View { Text(\"hi\") } }\n"
        "func configure() { print(\"configured\") }\n"
        "@main struct DemoApp: App {\n"
        "  init() { configure() }\n"
        "  var body: some Scene {\n"
        "    WindowGroup { RootView() }\n"
        "  }\n"
        "}\n",
    "import SwiftUI\n"
        "struct LinkView: View {\n"
        "  @Environment(\\.openURL) private var openURL\n"
        "  let title: String\n"
        "  init(title: String) { self.title = title }\n"
        "  var body: some View { Text(title) }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  var body: some View { Text(\"a\").bold() }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  var body: some View { Text(\"a\").padding(.top) }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  var body: some View { Text(\"a\").font(.system(size: 12)) }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  var body: some View { VStack { let x = 1; Text(\"a\") } }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  var body: some View { return Text(\"a\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  let a: Bool\n"
        "  let b: Bool\n"
        "  var body: some View { Text(\"a\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  let a: Int32\n"
        "  var body: some View { Text(\"a\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  let a: Int?\n"
        "  var body: some View { Text(\"a\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  let a = 1\n"
        "  var body: some View { Text(\"a\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  private let a: Int\n"
        "  var body: some View { Text(\"a\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  @State private var a = 1\n"
        "  var body: some View { Text(\"a\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  @State var a: Int\n"
        "  var body: some View { Text(\"a\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  @Binding var a: Double\n"
        "  var body: some View { Text(\"a\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  let names: [String]\n"
        "  var body: some View { ForEach(names, id: \\.self) { n in Text(n) } }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  let k: Int\n"
        "  var body: some View { ForEach(0..<k) { i in Text(\"a\") } }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  var body: some View { Button(\"Go\") {} }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  var body: some View { Other(a: 1) }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  var body: some View { Group { Text(\"a\") } }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  var body: some View { Text(verbatim: \"a\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  var body: some View { Text(\"a\", comment: \"b\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  var body: some View { Image(\"a\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  var body: some View { ZStack(alignment: .top) { Text(\"a\") } }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  let s: Double\n"
        "  var body: some View { VStack(spacing: s) { Text(\"a\") } }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  let on: Bool\n"
        "  var body: some View { VStack { if !on { Text(\"a\") } } }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  let on: Bool; let n: Int; let off: Bool\n"
        "  var body: some View { if on { Text(\"a\") } else if off { Text(\"b\") } }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  func f() {}\n"
        "  var body: some View { Text(\"a\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  var body: some View { Text(\"a\") }\n"
        "}\n"
        "struct Plain { var a: Int }\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  var body: some View { Text(\"a\") }\n"
        "}\n"
        "let k = 1\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  var body: some View { Text(\"a\") }\n"
        "}\n"
        "extension V { var x: Int { 1 } }\n",
    "import Elsewhere\n"
        "import SwiftUI\n"
        "struct V: View {\n"
        "  var body: some View { Text(\"a\") }\n"
        "}\n",
    "@testable import SwiftUI\n"
        "struct V: View { var body: some View { Text(\"a\") } }\n",
    "import SwiftUI\n"
        "struct V<T>: View {\n"
        "  var body: some View { Text(\"a\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View, Equatable {\n"
        "  var body: some View { Text(\"a\") }\n"
        "}\n",
    "import SwiftUI\n"
        "@MainActor struct V: View {\n"
        "  var body: some View { Text(\"a\") }\n"
        "}\n",
    "import SwiftUI\n"
        "private struct V: View {\n"
        "  var body: some View { Text(\"a\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  @ViewBuilder var body: some View { Text(\"a\") }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  var body: some View { Text(\"a\").opacity(-1) }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  var body: some View { Text(\"a\").frame(width: 1) }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  var body: some View { VStack { } }\n"
        "}\n",
    "import SwiftUI\n"
        "struct V: View {\n"
        "  let Text: String\n"
        "  var body: some View { Text(Text) }\n"
        "}\n",
};

/* A declaration elsewhere in the module that gives a name in the view another meaning. */
static const char *const k_shadowing[] = {
    "struct Text { init(_ s: String) {} }", "typealias VStack = Int", "extension View { func padding() -> some View { self } }",
    "extension View { func font(_ f: Font) -> some View { self } }", "extension Font { static let title = Font.body }",
    "extension ShapeStyle where Self == Color { static var red: Color { .blue } }", "struct String {}", "func Text(_ s: Int) {}",
    "@_exported import Elsewhere", "#if DEBUG\nstruct Text {}\n#endif", "protocol View {}", "extension Int { typealias String = Int }",
};
static const char *const k_not_shadowing[] = {
    "struct Row { let title: String; let red: Int; func padding() {} }", "extension Row { var title: Int { 1 } }", "import Foundation",
    "enum Kind { case title, red }",
};
static const char k_shadowed_view[] =
    "import SwiftUI\nstruct V: View { let s: String; var body: some View { VStack { Text(s).font(.title).foregroundStyle(.red).padding() } } }\n";

static int check_refusals(void) {
    char why[256];
    int bad = 0;
    for (size_t i = 0; i < sizeof(k_not_proven) / sizeof(k_not_proven[0]); i++)
        if (proven(k_not_proven[i], NULL, why)) { printf("FAIL [not proven %zu]: accepted\n%s\n", i, k_not_proven[i]); bad++; }
    for (size_t i = 0; i < sizeof(k_shadowing) / sizeof(k_shadowing[0]); i++)
        if (proven(k_shadowed_view, k_shadowing[i], why)) { printf("FAIL [shadowing]: accepted next to %s\n", k_shadowing[i]); bad++; }
    for (size_t i = 0; i < sizeof(k_not_shadowing) / sizeof(k_not_shadowing[0]); i++)
        if (!proven(k_shadowed_view, k_not_shadowing[i], why)) { printf("FAIL [not shadowing]: %s: %s\n", k_not_shadowing[i], why); bad++; }
    return bad;
}

static int run_reject(const RejectCase *t) {
    char dir[] = "/tmp/w29b.XXXXXX", src[512], obj[512], err[512] = {0};
    if (!mkdtemp(dir) || !put(dir, "M.swift", t->src, NULL, NULL)) return 1;
    snprintf(src, sizeof(src), "%s/M.swift", dir);
    snprintf(obj, sizeof(obj), "%s/ios.o", dir);
    SdOptions o;
    options(&o, "M");
    bool accepted = sd_compile_file_to_obj(src, obj, &o, err, sizeof(err));
    unlink(src);
    unlink(obj);
    rmdir(dir);
    if (!accepted && strstr(err, t->why)) return 0;
    printf("FAIL [%s]: %s (expected refusal: %s)\n", t->name, accepted ? "accepted" : err, t->why);
    return 1;
}

int main(void) {
    int pass = 0, fail = 0, running = 0, st;
    for (size_t i = 0; i < sizeof(k_reject) / sizeof(k_reject[0]); i++) {
        if (!k_reject[i].name) continue;
        if (run_reject(&k_reject[i])) fail++; else pass++;
    }
    if (check_refusals()) fail++; else pass++;
    fflush(stdout);
    const size_t nlive = 2 * (sizeof(k_live) / sizeof(k_live[0]));
    for (size_t i = 0; i < nlive + 6; i++) {
        if (running >= 5 && wait(&st) > 0) {
            running--;
            if (st) fail++; else pass++;
        }
        pid_t pid = fork();
        if (pid == 0) {
            const char *opt = i % 2 ? "-O" : "-Onone";
            _exit((i < nlive ? run_live(&k_live[i / 2], opt) : run_proof((int)(i - nlive) / 2, opt)) ? 1 : 0);
        }
        if (pid < 0) fail++; else running++;
    }
    while (running > 0 && wait(&st) > 0) {
        running--;
        if (st) fail++; else pass++;
    }
    printf("SUMMARY: %d passed, %d failed\n", pass, fail);
    return fail != 0;
}
