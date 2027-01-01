/*
 * test_rt_layout.c — compare rt_layout.c with swiftc and the runtime.
 *
 * For every type in kTypes the test adds two enums to tests/rt/layout.swift: Z<i> with two payload cases and Y<i> with
 * one payload case and one empty one. swiftc records which bits of a Z payload are spare, and value witness tables of
 * the running program tell the rest. The program prints all of it, and we compute the same from the description.
 *
 *   test_rt_layout [tests/rt/layout.swift]
 */
#include "parser.h"
#include "rt_source.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const char *const kTypes[] = {
    "Int", "Int8", "Int16", "Int32", "UInt64", "Float", "Double", "Bool", "String", "Character", "Substring", "[Int]",
    "[String: Int]", "Set<Int>", "ContiguousArray<Int>", "Duration", "UnsafePointer<Int>", "UnsafeRawPointer",
    "OpaquePointer", "ObjectIdentifier", "UnsafeBufferPointer<Int>", "UnsafeRawBufferPointer", "AnyIterator<Int>",
    "AnySequence<Int>", "Task<Int, Never>", "CGFloat", "CGPoint", "CGSize", "CGRect", "Data", "Never", "NSObject",
    "NSString", "C", "D", "Act", "GC<Int>", "AnyObject", "Any", "Error", "any P", "any Q", "any P & R", "any P & PP",
    "any Q & R", "C & P", "D & P & Q", "NSObject & P", "any P & Error", "any Error & Sendable", "any Sendable",
    "any Hashable", "Any.Type", "C.Type", "any P.Type", "any Q.Type", "(any (P & R).Type)", "() -> Void",
    "@convention(block) () -> Void", "@convention(c) () -> Void", "(Int, Bool)", "(Bool, Int)", "(Int8, Int32)",
    "(C, C)", "(Bool, Bool, Int)", "((Int8, Int), Bool)", "Int?", "Int8?", "Int32?", "Bool?", "Bool??", "Bool???",
    "C?", "C??", "String?", "String??", "[Int]?", "(any P)?", "(any Q)?", "Error?", "Any?", "Data?", "Data??",
    "(() -> Void)?", "C.Type?", "(any P.Type)?", "Never?", "S0?", "S0??", "E3?", "E3??", "M1?", "M2?", "M4?", "M7?",
    "Ind?", "S1?", "S3?", "S5?", "Weak?", "Range<Int>", "Range<Int>?", "Range<String>", "ClosedRange<Int>",
    "Result<Int, Error>", "Result<C, Error>", "Result<S0, Error>", "Result<S0, Never>", "Result<C, Never>",
    "S0", "S1", "S2", "S3", "S4", "S5", "Tup", "Metas", "Thin", "Voids", "Funcs", "Weak", "WeakB", "WeakD", "WeakObj",
    "WeakQ", "WeakQB", "Uno", "UnoOpt", "UnoD", "UnoDOpt", "UnoNS", "UnoQ", "UnoQOpt", "Unm", "UnmOpt", "UnmNS", "UnmQ", "UnmQOpt",
    "UnoCP", "UnoDP", "UnmCP", "UnoGC<C>", "Wrap", "IndWrap", "IndT<Int8>", "IndT<C>", "IndT2<C>", "IndT2<Int8>", "X14",
    "X15<C>",
    "WeakG<C>", "WeakG<NSObject>", "UnoG<C>", "UnoG<NSObject>",
    "Zero", "E1", "E2", "E3", "E5", "Ind", "IndOne", "IndSelf", "IndMix", "IndMix2", "M1", "M2", "M3", "M4", "M5", "M6",
    "M7", "M8", "M9", "M10", "M11", "M12", "M13", "M14", "M15", "M16", "M17", "M18", "M19", "M20", "M21", "M22", "One",
    "One2", "SP1", "SP2", "SP3", "SP4", "H8", "H64", "H128", "F3", "F5", "F5e", "F2e", "F2n",
    "Tags8", "Tags256", "Tags257", "Big8", "Big8b", "Big32", "Many8", "ManyB", "Many32",
    "G1<Int>", "G1<C>", "G1<G1<Bool>>", "G2<C, C>", "G2<Bool, Bool>", "G2<Int8, (Int8, Int)>", "GTwice<Int8>",
    "GMeta<Int>", "GMeta<C>", "GCls<C>", "GCls<NSObject>", "GNest<Int>", "GNest<Int>.In", "GNest<C>.Dep", "G3<Int>",
    "G3<C>", "GMix<C>", "GMix<Int>", "GOne<C>", "GOne<Int8>", "GOne<String>", "GNo<Int>", "X1<Int8>", "X1<C>", "X1<S0>",
    "X2<Int8>", "X2<C>", "X3<C>", "X3<NSObject>", "X4<C>", "X5<Int>", "X6<Int>", "X7<Int>", "X8<C>", "X9<Int>",
    "X9<C>", "X10<Int>", "X11<Int>", "X11<Int8>", "X12<C>", "X13<Qc>", "Buf", "Buf1", "Buf2", "Buf3", "Buf4", "Buf5", "Buf6", "BufG<C>",
    "[C]?", "G1<Bool>?", "GNest<Int>?",
    /* the runtime alone knows these */
    "Date", "UUID", "URL", "Date?", "G1<Date>", "(Int, URL)", "IndexSet",
};
#define NTYPES (sizeof(kTypes) / sizeof(kTypes[0]))

static const char kProgram[] =
    "import MachO\n"
    "var masks: [String: String] = [:]\n"
    "func readMasks() {\n"
    "    var size: UInt = 0\n"
    "    let h = UnsafeRawPointer(#dsohandle).assumingMemoryBound(to: mach_header_64.self)\n"
    "    guard let p = getsectiondata(h, \"__TEXT\", \"__swift5_mpenum\", &size) else { return }\n"
    "    var at = UnsafeRawPointer(p); let end = at + Int(size)\n"
    "    while at < end {\n"
    "        let name = at + Int(at.loadUnaligned(as: Int32.self)), words = at.loadUnaligned(fromByteOffset: 4, as: UInt32.self)\n"
    "        if name.load(as: UInt8.self) == 1 {\n"
    "            let d = name + 1 + Int((name + 1).loadUnaligned(as: Int32.self)), q = d + 8\n"
    "            let label = String(cString: (q + Int(q.load(as: Int32.self))).assumingMemoryBound(to: CChar.self))\n"
    "            var text = \"0:\"\n"
    "            if words & 1 == 1 {\n"
    "                let m = at.loadUnaligned(fromByteOffset: 8, as: UInt32.self)\n"
    "                text = \"\\(m >> 16):\" + (0..<Int(m & 0xffff)).map { String(format: \"%02x\", (at + 12).load(fromByteOffset: $0, as: UInt8.self)) }.joined()\n"
    "            }\n"
    "            masks[label] = text\n"
    "        }\n"
    "        at += 4 + Int(words >> 16) * 4\n"
    "    }\n"
    "}\n"
    "func facts(_ t: Any.Type) -> String {\n"
    "    let w = unsafeBitCast(t, to: UnsafePointer<UnsafeRawPointer>.self)[-1], f = w.load(fromByteOffset: 0x50, as: UInt32.self)\n"
    "    return \"\\(w.load(fromByteOffset: 0x40, as: Int.self)) \\(w.load(fromByteOffset: 0x48, as: Int.self)) \\((f & 0xff) + 1) \\(w.load(fromByteOffset: 0x54, as: UInt32.self)) \\(f & 0x10000 == 0 ? 1 : 0) \\(f & 0x100000 == 0 ? 1 : 0)\"\n"
    "}\n"
    "func show(_ i: Int, _ t: Any.Type, _ z: Any.Type, _ y: Any.Type) { print(i, facts(t), facts(z), facts(y), masks[\"Z\\(i)\"] ?? \"-\") }\n"
    "readMasks()\n";

static char *slurp(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *text = NULL;
    size_t len = 0, cap = 0;
    for (;;) {
        if (len + 4096 > cap) text = realloc(text, cap = cap * 2 + 65536);
        if (!text) break;
        size_t n = fread(text + len, 1, cap - len - 1, f);
        len += n;
        text[len] = '\0';
        if (!n) break;
    }
    fclose(f);
    return text;
}

static void cases(FILE *f, const char *head, int n) {
    fprintf(f, "enum %s", head);
    for (int i = 0; i < n; i++) fprintf(f, "%sc%d", i ? ", " : "", i);
    fprintf(f, " }\n");
}

typedef struct { unsigned long long size, stride, align, xi; int pod, takable; } Facts;

static int failures, checks;

static bool compare(const char *what, const char *type, const RtLayout *l, const Facts *w) {
    checks++;
    if (!l->fixed) return true;
    if (l->size == w->size && l->stride == w->stride && l->align == w->align && l->xi == w->xi &&
        l->pod == (w->pod != 0) && l->bitwise_takable == (w->takable != 0)) return true;
    failures++;
    printf("FAIL %s of %s: ours %u %u %u %u %d %d, swiftc %llu %llu %llu %llu %d %d\n", what, type, l->size, l->stride,
           l->align, l->xi, l->pod, l->bitwise_takable, w->size, w->stride, w->align, w->xi, w->pod, w->takable);
    return false;
}

/* "at:hex" for the bits that are not zero, as swiftc records them */
static void mask_text(const RtLayout *l, char *out, size_t cap) {
    uint32_t a = 0, b = l->size;
    while (b && !l->spare[b - 1]) b--;
    while (a < b && !l->spare[a]) a++;
    if (a == b) a = b = 0;
    size_t n = (size_t)snprintf(out, cap, "%u:", a);
    for (; a < b && n + 3 < cap; a++) n += (size_t)snprintf(out + n, cap - n, "%02x", l->spare[a]);
}

int main(int argc, char **argv) {
    char dir[] = "/tmp/rt_layout.XXXXXX", path[128], cmd[512];
    char *decls = slurp(argc > 1 ? argv[1] : "tests/rt/layout.swift");
    if (!decls || !mkdtemp(dir)) return 1;
    snprintf(path, sizeof(path), "%s/main.swift", dir);
    FILE *f = fopen(path, "wb");
    if (!f) return 1;
    fputs(decls, f);
    cases(f, "Tags8 { case ", 8);
    cases(f, "Tags256 { case ", 256);
    cases(f, "Tags257 { case ", 257);
    cases(f, "Big8 { case a(Int8), ", 300);
    cases(f, "Big8b { case a(Bool), ", 300);
    cases(f, "Big32 { case a(Int32), ", 700);
    cases(f, "Many8 { case a(Int8), b(Int8), ", 700);
    cases(f, "ManyB { case a(Bool), b(Bool), ", 20);
    cases(f, "Many32 { case a(Int32), b(Int32), ", 400);
    for (size_t i = 0; i < NTYPES; i++)
        fprintf(f, "enum Z%zu { case a(%s), b(%s) }\nenum Y%zu { case a(%s), b }\n", i, kTypes[i], kTypes[i], i, kTypes[i]);
    fclose(f);
    char *src = slurp(path);        /* what we read: the declarations without the program */
    f = fopen(path, "ab");
    if (!f || !src) return 1;
    fputs(kProgram, f);
    for (size_t i = 0; i < NTYPES; i++) fprintf(f, "typealias T%zu = %s\n", i, kTypes[i]);
    for (size_t i = 0; i < NTYPES; i++) fprintf(f, "show(%zu, T%zu.self, Z%zu.self, Y%zu.self)\n", i, i, i, i);
    fclose(f);
    snprintf(cmd, sizeof(cmd), "cd %s && xcrun swiftc -Onone -module-name M -suppress-warnings -target arm64-apple-macos15.0 "
             "main.swift -o p > log 2>&1 && ./p > out || { grep error: log | head -20; exit 1; }", dir);
    if (system(cmd)) return 1;
    snprintf(path, sizeof(path), "%s/out", dir);
    char *want = slurp(path);

    Arena arena;
    arena_init(&arena, 0);
    ParseResult res;
    RtDecl module = { .kind = RT_DECL_MODULE, .name = "M", .access = RT_ACCESS_PUBLIC };
    RtEmit e = { .arena = &arena, .module = &module };
    const SourceFile *file = parse_source_file(&arena, src, (uint32_t)strlen(src), &res);
    RtSource *s = rt_source_new(&e);
    if (!rt_source_add(s, file, RT_ORIGIN_FILE, NULL) || !rt_source_resolve(s)) {
        printf("FAIL: %s\n", e.error);
        return 1;
    }
    size_t nruntime = 0;
    clock_t t0 = clock();
    char *line = want;
    for (size_t i = 0; i < NTYPES; i++, line = line ? strchr(line, '\n') : NULL, line = line ? line + 1 : NULL) {
        Facts w[3];
        char mask[4096], ours[4096], name[32];
        size_t at = 0;
        int n = 0, used = 0;
        if (line && sscanf(line, "%zu%n", &at, &used) == 1) {
            const char *p = line + used;
            for (; n < 3 && sscanf(p, "%llu %llu %llu %llu %d %d%n", &w[n].size, &w[n].stride, &w[n].align, &w[n].xi,
                                   &w[n].pod, &w[n].takable, &used) == 6; n++) p += used;
            if (sscanf(p, "%4095s", mask) != 1) n = 0;
        }
        if (n != 3 || at != i) {
            printf("FAIL: no facts for %s\n", kTypes[i]);
            return 1;
        }
        const RtType *t = rt_source_parse_type(s, kTypes[i], NULL);
        const RtLayout *l = t ? rt_layout(&e, t, NULL) : NULL;
        snprintf(name, sizeof(name), "Z%zu", i);
        const RtDecl *z = rt_source_find(s, name);
        const RtLayout *zl = l && z ? rt_decl_layout(&e, z) : NULL;
        snprintf(name, sizeof(name), "Y%zu", i);
        const RtDecl *y = rt_source_find(s, name);
        const RtLayout *yl = zl && y ? rt_decl_layout(&e, y) : NULL;
        if (!yl) {
            printf("FAIL %s: refused: %s\n", kTypes[i], e.error ? e.error : "?");
            failures++;
            checks++;
            e.error = NULL;
            continue;
        }
        if (strcmp(kTypes[i], "UnoG<C>") == 0) {
            /* swiftc moves it bitwise (see its two enums below), the runtime's table says not to */
            checks++;
            if (w[0].takable || !l->bitwise_takable) {
                failures++;
                printf("FAIL %s: the runtime agrees with swiftc now, or we do not\n", kTypes[i]);
            }
            w[0].takable = 1;
        }
        compare("layout", kTypes[i], l, &w[0]);
        compare("two-payload enum", kTypes[i], zl, &w[1]);
        compare("optional-like enum", kTypes[i], yl, &w[2]);
        nruntime += !l->fixed;
        /* no record: the layout is for the runtime, or there is nothing to store */
        checks++;
        if (l->fixed) mask_text(l, ours, sizeof(ours));
        bool same = strcmp(mask, "-") == 0 ? !l->fixed || !l->size : l->fixed && strcmp(mask, ours) == 0;
        if (!same) {
            failures++;
            printf("FAIL spare bits of %s: ours %s, swiftc %s\n", kTypes[i], l->fixed ? ours : "unknown", mask);
        }
    }
    double ms = (double)(clock() - t0) * 1000.0 / CLOCKS_PER_SEC;
    printf("test_rt_layout: %zu types (%zu left to the runtime), %d checks, %d failures, %.2f ms\n", NTYPES, nruntime,
           checks, failures, ms);
    if (getenv("RT_KEEP")) printf("kept %s\n", dir);
    else {
        snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
        if (system(cmd)) return 1;
    }
    arena_free(&arena);
    free(decls);
    free(src);
    free(want);
    return failures != 0;
}
