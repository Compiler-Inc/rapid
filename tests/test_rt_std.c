/*
 * test_rt_std.c — compare the protocols in rt_std.c with the descriptors in the system's libraries, and the form of a
 * conformance to them with what swiftc writes.
 */
#include "rt_source.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Prints: symbol, class constraint, resilient, conformances and same-type requirements in the
 * signature, associated types. Then for each
 * conformance record of its own: protocol, resilient witnesses, fixed table. */
static const char kProgram[] =
    "import Foundation\nimport MachO\n"
    "protocol Own {}\n"
    "struct V: Hashable, Comparable, Codable, Identifiable, CustomStringConvertible, Own {\n"
    "    var id: Int; var description: String { \"\" }\n"
    "    static func < (a: V, b: V) -> Bool { a.id < b.id }\n"
    "}\n"
    "enum F: Int, CaseIterable, Error { case a, b }\n"
    "struct S: Sequence, IteratorProtocol { mutating func next() -> Int? { nil } }\n"
    "struct T: RandomAccessCollection { var startIndex: Int { 0 }; var endIndex: Int { 0 }; subscript(i: Int) -> Int { i } }\n"
    "func text(_ p: UnsafeRawPointer) -> String {\n"
    "    let o = Int(p.load(as: Int32.self))\n"
    "    return o == 0 ? \"\" : String(cString: (p + o).assumingMemoryBound(to: CChar.self))\n"
    "}\n"
    "func kinds(_ d: UnsafeRawPointer) -> String {\n"
    "    let n = Int(d.load(fromByteOffset: 12, as: Int32.self)), k = (0..<n).map { d.load(fromByteOffset: 24 + $0 * 12, as: UInt32.self) & 31 }\n"
    "    return \"\\(k.filter { $0 == 0 }.count) \\(k.filter { $0 == 1 }.count)\"\n"
    "}\n"
    "for name in CommandLine.arguments.dropFirst() {\n"
    "    guard let p = dlsym(UnsafeMutableRawPointer(bitPattern: -2), String(name.dropFirst())) else { print(name, \"-\"); continue }\n"
    "    let d = UnsafeRawPointer(p), f = d.load(as: UInt32.self)\n"
    "    print(name, (f >> 16) & 1 == 0 ? 1 : 0, (f >> 17) & 1, kinds(d), text(d + 20))\n"
    "}\n"
    "print(\"records\")\n"
    "var size: UInt = 0\n"
    "let h = UnsafeRawPointer(#dsohandle).assumingMemoryBound(to: mach_header_64.self)\n"
    "let base = UnsafeRawPointer(getsectiondata(h, \"__TEXT\", \"__swift5_proto\", &size)!)\n"
    "for i in 0..<Int(size) / 4 {\n"
    "    let e = base + i * 4, rec = e + Int(e.load(as: Int32.self)), pr = rec.load(as: Int32.self)\n"
    "    var pd = rec + Int(pr & ~1); if pr & 1 == 1 { pd = pd.load(as: UnsafeRawPointer.self) }\n"
    "    print(text(pd + 8), (rec.load(fromByteOffset: 12, as: UInt32.self) >> 16) & 1, rec.load(fromByteOffset: 8, as: Int32.self) != 0 ? 1 : 0)\n"
    "}\n";

static int failures, checks;

static void expect(bool ok, const char *name, const char *what, const char *got) {
    checks++;
    if (ok) return;
    failures++;
    printf("FAIL %s: %s: %s\n", name, what, got);
}

/* Equal as sets of words. */
static bool same_names(const RtDecl *d, const char *list) {
    size_t n = 0;
    for (const char *p = list; *p;) {
        size_t len = strcspn(p, " "), i = 0;
        while (i < d->nassoc && !(strlen(d->assoc_names[i]) == len && strncmp(d->assoc_names[i], p, len) == 0)) i++;
        if (i == d->nassoc) return false;
        n++;
        p += len + (p[len] == ' ');
    }
    return n == d->nassoc;
}

int main(void) {
    char dir[] = "/tmp/rt_std.XXXXXX", path[128], line[1024];
    Arena arena;
    arena_init(&arena, 0);
    RtDecl module = { .kind = RT_DECL_MODULE, .name = "M", .access = RT_ACCESS_PUBLIC };
    RtEmit e = { .arena = &arena, .module = &module };
    if (!mkdtemp(dir)) return 1;
    snprintf(path, sizeof(path), "%s/main.swift", dir);
    FILE *f = fopen(path, "wb");
    if (!f || fputs(kProgram, f) < 0 || fclose(f)) return 1;
    snprintf(path, sizeof(path), "%s/run.sh", dir);
    f = fopen(path, "wb");
    if (!f) return 1;
    fprintf(f, "cd %s && xcrun swiftc -Onone -module-name M -suppress-warnings -target arm64-apple-macos15.0 main.swift "
               "-o p > log 2>&1 && ./p", dir);
    for (size_t i = 0; rt_std_name(i); i++) {
        const RtDecl *d = rt_std_decl(&e, rt_std_name(i));
        if (d->kind == RT_DECL_PROTOCOL) fprintf(f, " '%s'", rt_symbol(&e, d, RT_SYM_DESCRIPTOR));
    }
    fprintf(f, " || head -20 log\n");
    fclose(f);
    snprintf(line, sizeof(line), "sh %s", path);
    FILE *in = popen(line, "r");
    if (!in) return 1;
    size_t i = 0, protocols = 0, records = 0, same_types = 0;
    bool in_records = false;
    while (fgets(line, sizeof(line), in)) {
        line[strcspn(line, "\n")] = '\0';
        char *rest = strchr(line, ' ');
        if (rest) *rest++ = '\0';
        if (!rest) {
            in_records = strcmp(line, "records") == 0;
            if (!in_records) expect(false, "program", "unexpected output", line);
        } else if (in_records) {
            int resilient = 0, fixed = 0;
            const RtDecl *d = rt_std_decl(&e, line);
            records++;
            expect(sscanf(rest, "%d %d", &resilient, &fixed) == 2 && resilient == !fixed, line, "record", rest);
            expect(d ? d->resilient == (resilient != 0) : fixed != 0, line, "form of a conformance", rest);
        } else {
            while (rt_std_name(i) && rt_std_decl(&e, rt_std_name(i))->kind != RT_DECL_PROTOCOL) i++;
            const char *name = rt_std_name(i);
            if (!name) { expect(false, line, "one name too many", rest); break; }
            const RtDecl *d = rt_std_decl(&e, name);
            i++;
            protocols++;
            expect(strcmp(line, rt_symbol(&e, d, RT_SYM_DESCRIPTOR)) == 0, name, "order", line);
            if (strcmp(rest, "-") == 0) {
                expect(d->is_marker, name, "no descriptor", line);
                expect(!d->resilient, name, "resilient without a descriptor", line);
                continue;
            }
            int class_bound = 0, resilient = 0, nreqs = 0, same = 0, used = 0;
            expect(sscanf(rest, "%d %d %d %d %n", &class_bound, &resilient, &nreqs, &same, &used) >= 4, name, "output", rest);
            expect(d->class_bound == (class_bound != 0), name, "class constraint", rest);
            expect(d->resilient == (resilient != 0), name, "resilient", rest);
            expect(same_names(d, rest + used), name, "associated types", rest);
            size_t ours = d->sig.nreqs;
            for (size_t k = 0; k < d->ninherited; k++) ours += !d->inherited[k]->is_marker;
            snprintf(path, sizeof(path), "ours %zu, library %d", ours, nreqs);
            expect(ours == (size_t)nreqs, name, "conformances demanded", path);
            same_types += (size_t)same;
        }
    }
    pclose(in);
    expect(records >= 10, "records", "too few", "");
    printf("test_rt_std: %zu protocols, %zu conformances of swiftc, %d checks, %d failures; %zu same-type "
           "requirements of the library are not in our table\n", protocols, records, checks, failures, same_types);
    snprintf(line, sizeof(line), "rm -rf %s", dir);
    if (system(line)) return 1;
    arena_free(&arena);
    return failures != 0;
}
