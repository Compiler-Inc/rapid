#include "../compiler/stdlib_emit.h"
#include <assert.h>
#include <unistd.h>

/* Array tests. */
static const char array_tests[] =
    "@_silgen_name(\"se_array_map\") func seMap(_ a: [Int], _ f: (Int) -> Int) -> [Int]\n"
    "@_silgen_name(\"se_array_filter\") func seFilter(_ a: [Int], _ f: (Int) -> Bool) -> [Int]\n"
    "@_silgen_name(\"se_array_compact_map\") func seCompactMap(_ a: [Int], _ f: (Int) -> Int?) -> [Int]\n"
    "@_silgen_name(\"se_array_reduce\") func seReduce(_ a: [Int], _ x: Int, _ f: (Int, Int) -> Int) -> Int\n"
    "@_silgen_name(\"se_array_flat_map\") func seFlatMap(_ a: [Int], _ f: (Int) -> [Int]) -> [Int]\n"
    "@_silgen_name(\"se_array_sorted\") func seSorted(_ a: [Int], _ f: (Int, Int) -> Bool) -> [Int]\n"
    "@_silgen_name(\"se_array_for_each\") func seForEach(_ a: [Int], _ f: (Int) -> Void)\n"
    "@_silgen_name(\"se_array_contains\") func seContains(_ a: [Int], _ f: (Int) -> Bool) -> Bool\n"
    "@_silgen_name(\"se_array_first\") func seFirst(_ a: [Int], _ f: (Int) -> Bool) -> Int?\n"
    "@_silgen_name(\"se_array_all_satisfy\") func seAll(_ a: [Int], _ f: (Int) -> Bool) -> Bool\n"
    "@_silgen_name(\"se_array_enumerated\") func seEnumerated(_ a: [Int]) -> [(Int, Int)]\n"
    "@_silgen_name(\"se_array_reversed\") func seReversed(_ a: [Int]) -> [Int]\n"
    "@_silgen_name(\"se_array_prefix\") func sePrefix(_ a: [Int], _ n: Int) -> [Int]\n"
    "@_silgen_name(\"se_array_suffix\") func seSuffix(_ a: [Int], _ n: Int) -> [Int]\n"
    "@_silgen_name(\"se_array_joined\") func seJoined(_ a: [[Int]]) -> [Int]\n"
    "\n"
    "func testArray() {\n"
    "    let samples: [[Int]] = [[], [7], [Int.min, Int.max, 0, -9, 2, 2, 5],\n"
    "                            Array(-60...90), Array(repeating: 0, count: 96)]\n"
    "    for a in samples {\n"
    "        let bias = a.count + 3\n"
    "        let test = { (x: Int) in (x & 1) == (bias & 1) }\n"
    "        let convert = { (x: Int) in test(x) ? x &+ bias : nil }\n"
    "        let chunk = { (x: Int) in test(x) ? [x, bias, x] : [] }\n"
    "        let fold = { (x: Int, y: Int) in (x &* bias) &- y }\n"
    "        let compare = { (x: Int, y: Int) in (x % bias) > (y % bias) }\n"
    "        precondition(seMap(a) { $0 &+ bias } == a.map { $0 &+ bias })\n"
    "        precondition(seFilter(a, test) == a.filter(test))\n"
    "        precondition(seCompactMap(a, convert) == a.compactMap(convert))\n"
    "        precondition(seReduce(a, bias, fold) == a.reduce(bias, fold))\n"
    "        precondition(seFlatMap(a, chunk) == a.flatMap(chunk))\n"
    "        precondition(seSorted(a, compare) == a.sorted(by: compare))\n"
    "        var trace: [Int] = []\n"
    "        seForEach(a) { trace.append($0) }\n"
    "        precondition(trace == a)\n"
    "        precondition(seContains(a, test) == a.contains(where: test))\n"
    "        precondition(seFirst(a, test) == a.first(where: test))\n"
    "        precondition(seAll(a, test) == a.allSatisfy(test))\n"
    "        precondition(seEnumerated(a).elementsEqual(a.enumerated(), by: ==))\n"
    "        precondition(seReversed(a) == Array(a.reversed()))\n"
    "        for n in [0, 1, a.count / 2, a.count, Int.max] {\n"
    "            precondition(sePrefix(a, n) == Array(a.prefix(n)))\n"
    "            precondition(seSuffix(a, n) == Array(a.suffix(n)))\n"
    "        }\n"
    "        var b = seFilter(a, test)\n"
    "        b.append(bias)\n"
    "        precondition(b == a.filter(test) + [bias])\n"
    "    }\n"
    "    let input = [Int.min, 2, 8, 7]\n"
    "    var calls = 0\n"
    "    precondition(seFirst(input) { calls += 1; return $0 == 2 } == 2 && calls == 2)\n"
    "    precondition(seContains(input) { calls += 1; return $0 == 8 } && calls == 5)\n"
    "    precondition(!seAll(input) { calls += 1; return $0 >= 0 } && calls == 6)\n"
    "    precondition(seFirst(input) { _ in true } == Int.min)\n"
    "    precondition(seJoined([]).isEmpty)\n"
    "    precondition(seJoined(samples) == Array(samples.joined()))\n"
    "    for _ in 0..<64 {\n"
    "        let alias = seFlatMap(input) { _ in input }\n"
    "        precondition(alias == Array(Array(repeating: input, count: input.count).joined()))\n"
    "        precondition(seJoined([input, [], input]) == input + input)\n"
    "    }\n"
    "}\n";

/* Associative collection tests. */
static const char collection_tests[] =
    "typealias SeDict = [Int:Int]\n"
    "@_silgen_name(\"se_dict_map_values\")\n"
    "func dictMapValues(_ d: SeDict, _ f: (Int) -> Int) -> SeDict\n"
    "@_silgen_name(\"se_dict_compact_map_values\")\n"
    "func dictCompactMapValues(_ d: SeDict, _ f: (Int) -> Int?) -> SeDict\n"
    "@_silgen_name(\"se_dict_filter\")\n"
    "func dictFilter(_ d: SeDict, _ f: (Int, Int) -> Bool) -> SeDict\n"
    "@_silgen_name(\"se_dict_merge\")\n"
    "func dictMerge(_ d: SeDict, _ other: SeDict, _ f: (Int, Int) -> Int) -> SeDict\n"
    "@_silgen_name(\"se_dict_keys\")\n"
    "func dictKeys(_ d: SeDict) -> [Int]\n"
    "@_silgen_name(\"se_dict_values\")\n"
    "func dictValues(_ d: SeDict) -> [Int]\n"
    "@_silgen_name(\"se_set_union\")\n"
    "func setUnion(_ a: Set<Int>, _ b: Set<Int>) -> Set<Int>\n"
    "@_silgen_name(\"se_set_intersection\")\n"
    "func setIntersection(_ a: Set<Int>, _ b: Set<Int>) -> Set<Int>\n"
    "@_silgen_name(\"se_set_subtracting\")\n"
    "func setSubtracting(_ a: Set<Int>, _ b: Set<Int>) -> Set<Int>\n"
    "\n"
    "func testCollections() {\n"
    "    let many = SeDict(uniqueKeysWithValues: (-96...96).map { ($0, $0 % 13) })\n"
    "    let cases: [SeDict] = [[:], [0: -123], [-5: 7, Int.min: Int.max, Int.max: Int.min], many]\n"
    "    for (n, d) in cases.enumerated() {\n"
    "        let snapshot = d\n"
    "        var calls = 0\n"
    "        let out = dictMapValues(d) { value in\n"
    "            calls += 1\n"
    "            return value &* 3 &+ n\n"
    "        }\n"
    "        precondition(out == d.mapValues { $0 &* 3 &+ n } && calls == d.count)\n"
    "        let transform: (Int) -> Int? = { $0 & 1 == 0 ? $0 &- n : nil }\n"
    "        precondition(dictCompactMapValues(d, transform) == d.compactMapValues(transform))\n"
    "        precondition(dictCompactMapValues(d) { _ in nil }.isEmpty)\n"
    "        precondition(dictFilter(d) { $0 &- n > $1 } == d.filter { $0.key &- n > $0.value })\n"
    "        precondition(dictFilter(d) { _, _ in true } == d)\n"
    "        precondition(dictKeys(d) == Array(d.keys))\n"
    "        precondition(dictValues(d) == Array(d.values))\n"
    "        for other in cases {\n"
    "            let old = other\n"
    "            let combine: (Int, Int) -> Int = { $0 &* 5 &- $1 &+ n }\n"
    "            calls = 0\n"
    "            var result = dictMerge(d, other) { a, b in\n"
    "                calls += 1\n"
    "                return combine(a, b)\n"
    "            }\n"
    "            precondition(result == d.merging(other, uniquingKeysWith: combine))\n"
    "            let a = Set(d.keys), b = Set(other.keys)\n"
    "            precondition(calls == a.intersection(b).count)\n"
    "            result[-200] = n\n"
    "            precondition(d == snapshot && other == old)\n"
    "            var union = setUnion(a, b)\n"
    "            precondition(union == a.union(b))\n"
    "            union.insert(-200)\n"
    "            precondition(setIntersection(a, b) == a.intersection(b))\n"
    "            precondition(setSubtracting(a, b) == a.subtracting(b))\n"
    "            precondition(setSubtracting(a, a).isEmpty && a == Set(d.keys) && b == Set(other.keys))\n"
    "        }\n"
    "    }\n"
    "}\n";

/* Numeric tests. */
static const char number_tests[] =
    "@_silgen_name(\"se_number_parse_int\") func seParseInt(_ text: String) -> Int?\n"
    "@_silgen_name(\"se_number_parse_double\") func seParseDouble(_ text: String) -> Double?\n"
    "@_silgen_name(\"se_number_parse_bool\") func seParseBool(_ text: String) -> Bool?\n"
    "@_silgen_name(\"se_number_format_int\") func seFormatInt(_ value: Int) -> String\n"
    "@_silgen_name(\"se_number_format_double\") func seFormatDouble(_ value: Double) -> String\n"
    "@_silgen_name(\"se_number_format_bool\") func seFormatBool(_ value: Bool) -> String\n"
    "\n"
    "func testNumber() {\n"
    "    let samples = [\n"
    "        \"\", \" \", \"+\", \"-\", \"0\", \"-0\", \"+00007\", \"42 \", \"\\t3\", \"1_000\",\n"
    "        \"0x10\", \"1\\u{0}2\", \"\\u{ff11}\\u{ff12}\", \"true\", \"false\", \"TRUE\", \"False\",\n"
    "        \"9223372036854775807\", \"9223372036854775808\", \"-9223372036854775808\",\n"
    "        \"-9223372036854775809\", \"1.25\", \".5\", \"2.\", \"2e\", \"-3.2E+15\",\n"
    "        \"-1e-9000\", \"1e9000\", \"0x1.2p3\", \"inf\", \"-infinity\", \"nan\", \"-nan\",\n"
    "        String(repeating: \"0\", count: 80) + \"71\", String(repeating: \"9\", count: 400)\n"
    "    ]\n"
    "    for text in samples {\n"
    "        precondition(seParseInt(text) == Int(text))\n"
    "        precondition(seParseBool(text) == Bool(text))\n"
    "        precondition(seParseDouble(text)?.bitPattern == Double(text)?.bitPattern)\n"
    "    }\n"
    "    for x in [Int.min, Int.min + 1, -1, 0, 1, Int.max] {\n"
    "        let text = seFormatInt(x)\n"
    "        precondition(text == String(x) && seParseInt(text) == x)\n"
    "    }\n"
    "    for x in [false, true] {\n"
    "        let text = seFormatBool(x)\n"
    "        precondition(text == String(x) && seParseBool(text) == x)\n"
    "    }\n"
    "    let numbers: [Double] = [0, -0.0, -1.5, 1.0 / 3.0, .pi, .leastNonzeroMagnitude,\n"
    "                             .leastNormalMagnitude, .greatestFiniteMagnitude,\n"
    "                             .infinity, -.infinity, .nan]\n"
    "    for x in numbers {\n"
    "        let text = seFormatDouble(x)\n"
    "        precondition(text == String(x))\n"
    "        if !x.isNaN { precondition(seParseDouble(text)?.bitPattern == x.bitPattern) }\n"
    "    }\n"
    "    for i in 0..<128 {\n"
    "        let text = seFormatInt(Int.max - i)\n"
    "        precondition(seParseInt(text) == Int.max - i && seParseBool(text) == nil)\n"
    "        precondition(seParseDouble(text) == Double(text) && text == String(Int.max - i))\n"
    "    }\n"
    "}\n";

/* String tests. */
static const char string_tests[] =
    "@_silgen_name(\"se_string_count\") func string_count(_ x0: String) -> Int\n"
    "@_silgen_name(\"se_string_is_empty\") func string_is_empty(_ x0: String) -> Bool\n"
    "@_silgen_name(\"se_string_has_prefix\") func string_has_prefix(_ x0: String, _ x1: String) -> Bool\n"
    "@_silgen_name(\"se_string_has_suffix\") func string_has_suffix(_ x0: String, _ x1: String) -> Bool\n"
    "@_silgen_name(\"se_string_uppercased\") func string_uppercased(_ x0: String) -> String\n"
    "@_silgen_name(\"se_string_lowercased\") func string_lowercased(_ x0: String) -> String\n"
    "@_silgen_name(\"se_string_split\") func string_split(_ x0: String, _ x1: Character) -> [Substring]\n"
    "@_silgen_name(\"se_string_components\") func string_components(_ x0: String, _ x1: String) -> [String]\n"
    "@_silgen_name(\"se_string_trimmed\") func string_trimmed(_ x0: String) -> String\n"
    "@_silgen_name(\"se_string_contains\") func string_contains(_ x0: String, _ x1: String) -> Bool\n"
    "@_silgen_name(\"se_string_index\") func string_index(_ x0: String, _ x1: Int) -> String.Index\n"
    "@_silgen_name(\"se_string_substring\") func string_substring(_ x0: String, _ x1: String.Index, _ x2: String.Index) -> Substring\n"
    "@_silgen_name(\"se_string_character\") func string_character(_ s: String, _ i: String.Index) -> Character\n"
    "@_silgen_name(\"se_string_joined\") func string_joined(_ parts: [String], _ sep: String) -> String\n"
    "\n"
    "func testString() {\n"
    "    let cluster: Character = \"👩🏾‍🚀\"\n"
    "    precondition(string_joined([], \"x\").isEmpty)\n"
    "    for s in [\"\", \" \\t\\n\", \"one,,two,\", \"e\\u{301},éß\", \"👩🏾‍🚀a👩🏾‍🚀\\0b\", \"a\\r\\nb\",\n"
    "              \"\\u{2002}  Küche 世界 \\n\", String(repeating: \"ßβ,👩🏾‍🚀,a\\u{301}\", count: 17)] {\n"
    "        precondition(string_count(s) == s.count)\n"
    "        precondition(string_is_empty(s) == s.isEmpty)\n"
    "        precondition(string_uppercased(s) == s.uppercased() && string_lowercased(s) == s.lowercased())\n"
    "        precondition(string_trimmed(s) == s.trimmingCharacters(in: .whitespacesAndNewlines))\n"
    "        for p in [\"\", \",\", \",,\", \"é\", \"ß\", \"👩🏾‍🚀\", \"a\\r\\nb\", s] {\n"
    "            precondition(string_has_prefix(s, p) == s.hasPrefix(p))\n"
    "            precondition(string_has_suffix(s, p) == s.hasSuffix(p))\n"
    "            precondition(string_contains(s, p) == s.contains(p))\n"
    "            precondition(string_components(s, p) == s.components(separatedBy: p))\n"
    "            let parts = [s, \"\", p, \"e\\u{301}\", s]\n"
    "            precondition(string_joined(parts, p) == parts.joined(separator: p))\n"
    "        }\n"
    "        for sep in [cluster, \",\", \"é\"] {\n"
    "            precondition(string_split(s, sep) == s.split(separator: sep))\n"
    "        }\n"
    "        for i in 0...s.count {\n"
    "            let index = s.index(s.startIndex, offsetBy: i)\n"
    "            precondition(string_index(s, i) == index)\n"
    "            if index != s.endIndex { precondition(string_character(s, index) == s[index]) }\n"
    "            precondition(string_substring(s, index, s.endIndex) == s[index...])\n"
    "            precondition(string_substring(s, s.startIndex, index) == s[..<index])\n"
    "        }\n"
    "    }\n"
    "    let result = string_split(String(repeating: \"key,\", count: 15), \",\")\n"
    "    precondition(result.map(String.init) == Array(repeating: \"key\", count: 15))\n"
    "}\n";

/* Optional and range tests. */
static const char optional_tests[] =
    "@_silgen_name(\"se_optional_map\") func optMap(_ x: Int?, _ f: (Int) -> Int) -> Int?\n"
    "@_silgen_name(\"se_optional_flat_map\") func optFlat(_ x: Int?, _ f: (Int) -> Int?) -> Int?\n"
    "@_silgen_name(\"se_range_match\") func rangeMatch(_ r: ClosedRange<Int>, _ x: Int) -> Bool\n"
    "@_silgen_name(\"se_range_clamp\") func rangeClamp(_ x: Int, _ r: ClosedRange<Int>) -> Int\n"
    "@_silgen_name(\"se_range_stride\") func rangeStride(_ a: Int, _ b: Int, _ step: Int) -> [Int]\n"
    "\n"
    "func testOptional() {\n"
    "    var calls = 0\n"
    "    for value: Int? in [nil, .min, -1, 0, 1, .max] {\n"
    "        let start = calls\n"
    "        let mapped = optMap(value) { calls += 1; return $0 &+ start }\n"
    "        precondition(mapped == value.map { $0 &+ start })\n"
    "        let flat = optFlat(value) { calls += 1; return $0 < 0 ? nil : $0 &- start }\n"
    "        precondition(flat == value.flatMap { $0 < 0 ? nil : $0 &- start })\n"
    "        precondition(calls == start + (value == nil ? 0 : 2))\n"
    "    }\n"
    "    for r in [Int.min...Int.max, -3...4, 0...0, Int.min...0, 0...Int.max] {\n"
    "        for n in [Int.min, -9, -3, 0, 1, 4, 5, Int.max] {\n"
    "            precondition(rangeMatch(r, n) == (r ~= n))\n"
    "            precondition(rangeClamp(n, r) == min(max(n, r.lowerBound), r.upperBound))\n"
    "        }\n"
    "    }\n"
    "    for (a, b, step) in [(0, 0, 1), (6, -3, -1), (5, 10, -3), (-21, 5, 2), (0, 5000, 7)] {\n"
    "        precondition(rangeStride(a, b, step) == Array(stride(from: a, to: b, by: step)))\n"
    "    }\n"
    "}\n";

/* Re-enter an emitted function from another function's callback. An
 * escaped closure would leave a reference to its captured object. */
static const char ownership_tests[] =
    "final class Lifetime { var destroyed = 0 }\n"
    "final class Counter {\n"
    "    let lifetime: Lifetime\n"
    "    var calls = 0\n"
    "    init(_ lifetime: Lifetime) { self.lifetime = lifetime }\n"
    "    deinit { lifetime.destroyed += 1 }\n"
    "}\n"
    "@inline(never) func reenter(_ counter: Counter, _ a: [Int]) {\n"
    "    let result = dictMapValues([1: 3, 2: 4]) { bias in\n"
    "        seReduce(a, bias) { acc, x in\n"
    "            counter.calls += 1\n"
    "            return optMap(x) { $0 &+ acc }!\n"
    "        }\n"
    "    }\n"
    "    let sum = a.reduce(0, &+)\n"
    "    precondition(result == [1: sum &+ 3, 2: sum &+ 4])\n"
    "    precondition(counter.calls == a.count * 2)\n"
    "}\n"
    "func testOwnership() {\n"
    "    let lifetime = Lifetime()\n"
    "    for i in 0..<64 {\n"
    "        reenter(Counter(lifetime), Array(0..<i))\n"
    "        precondition(lifetime.destroyed == i + 1)\n"
    "    }\n"
    "}\n";

/* Compile this file with compiler/stdlib_emit.c, then run on arm64.
 * --emit-only leaves the object and Swift client in the build directory. */
int main(int argc, char **argv) {
    bool emit_only = argc == 2 && !strcmp(argv[1], "--emit-only");
    assert(argc == 1 || emit_only);
    char temp[] = "stdlib.XXXXXX";
    if (!emit_only) assert(mkdtemp(temp) && chdir(temp) == 0);
    MeBuilder obj;
    me_init(&obj);
    obj.subsections_via_symbols = true;
    int text = me_sec(&obj, "__TEXT", "__text", 2,
                      S_REGULAR | S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS);
    assert(!se_emit(NULL, text, "_bad", SE_ARRAY_MAP));
    assert(!se_emit(&obj, -1, "_bad", SE_ARRAY_MAP));
    assert(!se_emit(&obj, text, "_bad", SE_COUNT));
    assert(!se_emit(&obj, text, "", SE_ARRAY_MAP));
    assert(!se_name((SeOp)-1) && !se_name(SE_COUNT));
    assert(!obj.secs[text].len && !obj.nsyms);
    assert(se_emit_all(&obj, text, "_se_"));
    size_t size = obj.secs[text].len;
    assert(size && !se_emit_all(&obj, text, "_se_"));
    assert(!se_emit(&obj, text, "_se_array_map", SE_ARRAY_MAP));
    assert(obj.secs[text].len == size);
    for (int op = 0; op < SE_COUNT; ++op) {
        char name[128];
        int n = snprintf(name, sizeof(name), "_se_%s", se_name((SeOp)op));
        assert(n > 0 && (size_t)n < sizeof(name));
        int idx = me_find_sym(&obj, name);
        assert(idx >= 0 && obj.syms[idx].is_ext && obj.syms[idx].sec_idx == text);
        assert(obj.syms[idx].sec_off < size && !(obj.syms[idx].sec_off & 3));
    }
    assert(me_write_obj(&obj, "Helpers.o", 0x000e0000, 0x001b0000));
    me_free(&obj);
    FILE *f = fopen("Client.swift", "w");
    assert(f && fputs("import Foundation\n", f) >= 0);
    const char *parts[] = {array_tests, collection_tests, number_tests,
                           string_tests, optional_tests, ownership_tests};
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); ++i) {
        assert(fputs(parts[i], f) >= 0 && fputc('\n', f) != EOF);
    }
    assert(fputs("@main struct Client {\n"
                 "    static func main() {\n"
                 "        testArray()\n"
                 "        testCollections()\n"
                 "        testNumber()\n"
                 "        testString()\n"
                 "        testOptional()\n"
                 "        testOwnership()\n"
                 "        print(\"stdlib differential tests passed\")\n"
                 "    }\n"
                 "}\n", f) >= 0 && fclose(f) == 0);
    printf("emitted %d native helpers (%zu bytes)\n", SE_COUNT, size);
    if (emit_only) return 0;
    assert(system("timeout 5 swiftc -parse-as-library -swift-version 6 -warnings-as-errors "
                  "Client.swift Helpers.o -o client") == 0);
    assert(system("timeout 5 ./client") == 0);
    assert(!remove("Helpers.o") && !remove("Client.swift") && !remove("client"));
    assert(!chdir("..") && !rmdir(temp));
    return 0;
}
