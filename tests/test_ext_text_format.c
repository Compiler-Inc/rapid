#include "../compiler/text_format_emit.h"
#include <assert.h>
#include <unistd.h>

/* Regex tests. */
static const char regex_tests[] =
    "@_silgen_name(\"tf_regex_compile\") func tf_regex_compile(_ p: String) throws -> NSRegularExpression\n"
    "@_silgen_name(\"tf_regex_compile_icase\") func tf_regex_compile_icase(_ p: String) throws -> NSRegularExpression\n"
    "@_silgen_name(\"tf_regex_first\") func tf_regex_first(_ r: NSRegularExpression, _ s: String) -> NSTextCheckingResult?\n"
    "@_silgen_name(\"tf_regex_all\") func tf_regex_all(_ r: NSRegularExpression, _ s: String) -> [NSTextCheckingResult]\n"
    "@_silgen_name(\"tf_regex_replace\") func tf_regex_replace(_ r: NSRegularExpression, _ s: String, _ replacement: String) -> String\n"
    "@_silgen_name(\"tf_regex_contains\") func tf_regex_contains(_ r: NSRegularExpression, _ s: String) -> Bool\n"
    "@_silgen_name(\"tf_regex_split\") func tf_regex_split(_ r: NSRegularExpression, _ s: String) -> [String]\n"
    "@_silgen_name(\"tf_regex_literal\") func tf_regex_literal(_ p: String) throws -> Regex<AnyRegexOutput>\n"
    "@_silgen_name(\"tf_regex_literal_contains\") func tf_regex_literal_contains(_ r: Regex<AnyRegexOutput>, _ s: String) -> Bool\n"
    "@_silgen_name(\"tf_regex_literal_first\") func tf_regex_literal_first(_ r: Regex<AnyRegexOutput>, _ s: String) -> Regex<AnyRegexOutput>.Match?\n"
    "func testRegex() throws {\n"
    "    do {\n"
    "        _ = try tf_regex_compile(\"[\")\n"
    "        preconditionFailure()\n"
    "    } catch let e as NSError {\n"
    "        do {\n"
    "            _ = try NSRegularExpression(pattern: \"[\")\n"
    "            preconditionFailure()\n"
    "        } catch let other as NSError {\n"
    "            precondition(e.domain == other.domain && e.code == other.code)\n"
    "        }\n"
    "    }\n"
    "    do { _ = try tf_regex_compile_icase(\"(\"); preconditionFailure() } catch {}\n"
    "    do { _ = try tf_regex_literal(\"[\"); preconditionFailure() } catch {}\n"
    "    let cases = [\n"
    "        (\"([a-z]+)([0-9]+)\", \"😀ab17 xxCD45 é e\\u{301} a00000\", \"$2:$1\"),\n"
    "        (\",\", \",first,,last,\", \"|\"), (\"(?=b)\", \"abba\", \"!\"),\n"
    "        (\"^|$\", \"x\", \".\"), (\"abc\", \"none\", \"x\"), (\"z\", \"\", \"a\"),\n"
    "        (\"(a)?(b+)\", \"bb abb\", \"$1/$2\")\n"
    "    ]\n"
    "    for (pattern, s, template) in cases {\n"
    "        let ns = s as NSString\n"
    "        let range = NSRange(location: 0, length: ns.length)\n"
    "        for icase in [false, true] {\n"
    "            let r = try icase ? tf_regex_compile_icase(pattern) : tf_regex_compile(pattern)\n"
    "            let ref = try NSRegularExpression(pattern: pattern, options: icase ? .caseInsensitive : [])\n"
    "            let all = ref.matches(in: s, range: range)\n"
    "            let found = tf_regex_all(r, s)\n"
    "            precondition(found.count == all.count)\n"
    "            precondition(tf_regex_contains(r, s) == !all.isEmpty)\n"
    "            precondition(tf_regex_first(r, s)?.range == all.first?.range)\n"
    "            var parts = [String](), pos = 0\n"
    "            for (a, b) in zip(found, all) {\n"
    "                precondition(a.numberOfRanges == b.numberOfRanges)\n"
    "                for i in 0..<b.numberOfRanges { precondition(a.range(at: i) == b.range(at: i)) }\n"
    "                parts.append(ns.substring(with: NSRange(location: pos, length: b.range.location-pos)))\n"
    "                pos = NSMaxRange(b.range)\n"
    "            }\n"
    "            parts.append(ns.substring(from: pos))\n"
    "            precondition(tf_regex_split(r, s) == parts)\n"
    "            let replaced = ref.stringByReplacingMatches(in: s, range: range, withTemplate: template)\n"
    "            precondition(tf_regex_replace(r, s, template) == replaced)\n"
    "        }\n"
    "        let literal = try tf_regex_literal(pattern)\n"
    "        let expected = s.firstMatch(of: try Regex(pattern))\n"
    "        let result = tf_regex_literal_first(literal, s)\n"
    "        precondition(tf_regex_literal_contains(literal, s) == (expected != nil))\n"
    "        precondition(result?.range == expected?.range)\n"
    "        precondition(result?.output.map { $0.range } == expected?.output.map { $0.range })\n"
    "    }\n"
    "}\n";

static const char regex_checks[] =
    "@_silgen_name(\"tf_regex_literal_all\") func literalAll(_ r: Regex<AnyRegexOutput>, _ s: String) -> [Regex<AnyRegexOutput>.Match]\n"
    "@_silgen_name(\"tf_regex_literal_replace\") func literalReplace(_ r: Regex<AnyRegexOutput>, _ s: String, _ t:String) -> String\n"
    "@_silgen_name(\"tf_regex_literal_split\") func literalSplit(_ r: Regex<AnyRegexOutput>, _ s: String) -> [Substring]\n"
    "@_silgen_name(\"tf_regex_literal_icase\") func literalIcase(_ r: Regex<AnyRegexOutput>) -> Regex<AnyRegexOutput>\n"
    "\n"
    "func testNativeRegex() throws {\n"
    "    for (pattern,text) in [(\"[0-9]+\",\"10red11blue13\"), (\"x+\", \"XXx①xx\"),\n"
    "        (\"(a)(b)\", \"🧑🏽‍🚀ABaBαβ\"), (\"é\", \"éE\\u{301}e\\u{301}\"), (\"^|$\", \"🥑\"),\n"
    "        (\"_\", \"__foo__BAR_\"), (\"no match\", \"\"), (\"a*\", \"bbaaa\")] {\n"
    "        let original = try tf_regex_literal(pattern)\n"
    "        let folded = literalIcase(original)\n"
    "        for (actual,expected) in [(original,original),(folded,original.ignoresCase())] {\n"
    "            let native = text.matches(of:expected)\n"
    "            let matches = literalAll(actual,text)\n"
    "            precondition(matches.map(\\.range) == native.map(\\.range))\n"
    "            precondition(tf_regex_literal_first(actual,text)?.range == native.first?.range)\n"
    "            precondition(tf_regex_literal_contains(actual,text) == !native.isEmpty)\n"
    "            let split = text.split(separator:expected,omittingEmptySubsequences:false)\n"
    "            precondition(literalSplit(actual,text) == split)\n"
    "            for sub in [\"\", \"$1\", String(repeating:\"界\",count:12)] {\n"
    "                precondition(literalReplace(actual,text,sub) == text.replacing(expected,with:sub))\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "}\n";

/* String tests. */
static const char string_tests[] =
    "@_silgen_name(\"tf_replace\") func textReplace(_ s: String, _ target: String, _ replacement: String) -> String\n"
    "@_silgen_name(\"tf_trim\") func textTrim(_ s: String, _ set: CharacterSet) -> String\n"
    "@_silgen_name(\"tf_pad\") func textPad(_ s: String, _ length: Int, _ pad: String, _ start: Int) -> String?\n"
    "@_silgen_name(\"tf_drop_first\") func textDropFirst(_ s: String, _ n: Int) -> String\n"
    "@_silgen_name(\"tf_drop_last\") func textDropLast(_ s: String, _ n: Int) -> String\n"
    "@_silgen_name(\"tf_common_prefix\") func textPrefix(_ a: String, _ b: String) -> String\n"
    "@_silgen_name(\"tf_lines\") func textLines(_ s: String) -> [Substring]\n"
    "@_silgen_name(\"tf_words\") func textWords(_ s: String) -> [Substring]\n"
    "@_silgen_name(\"tf_utf8_count\") func textByteCount(_ s: String) -> Int\n"
    "@_silgen_name(\"tf_utf8_bytes\") func textBytes(_ s: String) -> [UInt8]\n"
    "@_silgen_name(\"tf_utf8_slice\") func textByteSlice(_ s: String, _ lo: Int, _ hi: Int) -> String?\n"
    "@_silgen_name(\"tf_slice\") func textSlice(_ s: String, _ lo: Int, _ hi: Int) -> String?\n"
    "\n"
    "func testString() {\n"
    "    let family = \"👩🏾‍👩‍👦\"\n"
    "    let example = \"Ae\\u{301}🇫🇷\" + family + \"\\r\\nZ\"\n"
    "    let long = String(repeating: example, count: 32)\n"
    "    let foreign = NSString(string: long) as String\n"
    "    let separator = \"\\r\\n\\u{85}\\u{2028}\\u{2029}\"\n"
    "    let spaces = \"\\t\\u{a0}\\u{2004} hello 🌍\\r\\n\\nlast \"\n"
    "    let set = CharacterSet(charactersIn: \"AaeZ\\t\\r\\n \")\n"
    "    for s in [\"\", \"abc\", example, separator, spaces, foreign, \"x\\0y🌍\", long] {\n"
    "        precondition(textByteCount(s) == s.utf8.count)\n"
    "        precondition(textBytes(s) == Array(s.utf8))\n"
    "        precondition(textLines(s) == s.split(whereSeparator: \\.isNewline))\n"
    "        precondition(textWords(s) == s.split(whereSeparator: \\.isWhitespace))\n"
    "        precondition(textTrim(s,set) == s.trimmingCharacters(in: set))\n"
    "        precondition(textPrefix(s,example) == s.commonPrefix(with: example))\n"
    "        precondition(textReplace(s, family, \"x\") == s.replacingOccurrences(of: family, with: \"x\"))\n"
    "        for n in [-1, 0, 1, 2, 7, s.count, s.count+1, Int.max] {\n"
    "            precondition(textDropFirst(s,n) == String(s.dropFirst(max(n,0))))\n"
    "            precondition(textDropLast(s,n) == String(s.dropLast(max(n,0))))\n"
    "        }\n"
    "        precondition(textSlice(s,0,s.count) == s)\n"
    "        precondition(textByteSlice(s,0,s.utf8.count) == s)\n"
    "        for (lo,hi) in [(Int.min,0), (1,0), (-2,-1), (0,Int.max)] {\n"
    "            precondition(textSlice(s,lo,hi) == nil && textByteSlice(s,lo,hi) == nil)\n"
    "        }\n"
    "    }\n"
    "    for i in 0...example.count {\n"
    "        for j in i...example.count {\n"
    "            let ref = String(example.dropFirst(i).prefix(j-i))\n"
    "            precondition(textSlice(example,i,j) == ref)\n"
    "        }\n"
    "    }\n"
    "    let bytes = example.utf8\n"
    "    for i in 0...bytes.count {\n"
    "        for j in i...bytes.count {\n"
    "            let ref = String(bytes.dropFirst(i).prefix(j-i))\n"
    "            precondition(textByteSlice(example,i,j) == ref)\n"
    "        }\n"
    "    }\n"
    "    let parts = textWords(String(repeating: \"word \", count: 200))\n"
    "    precondition(parts.count == 200 && parts[199] == \"word\")\n"
    "    precondition(textReplace(\"a:b\", \":\", long) == \"a\" + long + \"b\")\n"
    "    precondition(textPad(\"ab\", 7, \"🌍x\", 2) == \"ab\".padding(toLength: 7, withPad: \"🌍x\", startingAt: 2))\n"
    "    precondition(textPad(\"hi\", 8, \"abc\", 1) == \"hibcabca\")\n"
    "    precondition(textPad(\"abc\", 1, \".\", 0) == \"a\")\n"
    "    precondition(textPad(\"a\", -1, \".\", 0) == nil)\n"
    "    precondition(textPad(\"a\", 8, \"\", 0) == nil)\n"
    "    precondition(textPad(\"a\", 8, \"abc\", 3) == nil)\n"
    "    precondition(textPad(\"a\", 8, \"abc\", -1) == nil)\n"
    "}\n";

/* Formatting tests. */

static const char formatting_tests[] =
    "@_silgen_name(\"tf_format_number\") func tfNumber(_ v: Double, _ locale: Locale) -> String\n"
    "@_silgen_name(\"tf_format_percent\") func tfPercent(_ v: Double, _ locale: Locale) -> String\n"
    "@_silgen_name(\"tf_format_currency\") func tfCurrency(_ v: Double, _ code: String, _ locale: Locale) -> String\n"
    "@_silgen_name(\"tf_format_bytes\") func tfBytes(_ n: Int64, _ locale: Locale) -> String\n"
    "@_silgen_name(\"tf_format_duration\") func tfDuration(_ d: Duration, _ locale: Locale) -> String\n"
    "@_silgen_name(\"tf_format_iso8601\") func tfISO(_ date: Date, _ style: Date.ISO8601FormatStyle) -> String\n"
    "@_silgen_name(\"tf_parse_iso8601\") func tfParseISO(_ s: String, _ style: Date.ISO8601FormatStyle) -> Date?\n"
    "\n"
    "func testFormatting() {\n"
    "    for id in [\"en_US\", \"fr_FR\", \"ar_EG\", \"hi_IN\", \"ja_JP\"] {\n"
    "        let locale = Locale(identifier: id)\n"
    "        let number = FloatingPointFormatStyle<Double>(locale: locale)\n"
    "        let percent = FloatingPointFormatStyle<Double>.Percent(locale: locale)\n"
    "        let bytes = ByteCountFormatStyle(style: .file, locale: locale)\n"
    "        let duration = Duration.TimeFormatStyle(pattern: .hourMinuteSecond, locale: locale)\n"
    "        for x: Double in [-1234567.891, -0.0, 0, 0.12345, 9999999.5, .infinity, .nan] {\n"
    "            precondition(tfNumber(x, locale) == number.format(x))\n"
    "            precondition(tfPercent(x, locale) == percent.format(x))\n"
    "            for code in [\"USD\", \"EUR\", \"JPY\", \"KWD\"] {\n"
    "                let currency = FloatingPointFormatStyle<Double>.Currency(code: code, locale: locale)\n"
    "                precondition(tfCurrency(x, code, locale) == currency.format(x))\n"
    "            }\n"
    "        }\n"
    "        for n: Int64 in [-9876543, 0, 1, 999, 1000, 1024, 1048576, 1 << 47, .max] {\n"
    "            precondition(tfBytes(n, locale) == bytes.format(n))\n"
    "        }\n"
    "        for d: Duration in [.seconds(-3661), .zero, .milliseconds(1599), .seconds(86401)] {\n"
    "            precondition(tfDuration(d, locale) == duration.format(d))\n"
    "        }\n"
    "    }\n"
    "    for style in [Date.ISO8601FormatStyle(),\n"
    "                  .init(includingFractionalSeconds: true),\n"
    "                  .init(timeZone: TimeZone(secondsFromGMT: 19800)!)] {\n"
    "        for seconds in [-2208988800.0, -0.25, 0, 951782400.75, 1700000000.125] {\n"
    "            let date = Date(timeIntervalSince1970: seconds)\n"
    "            let text = style.format(date)\n"
    "            precondition(tfISO(date, style) == text)\n"
    "            precondition(tfParseISO(text, style) == (try? style.parse(text)))\n"
    "        }\n"
    "        for s in [\"\", \"invalid\", \"2000-02-29T23:59:59Z\", \"2024-07-09T12:34:56.789+05:30\",\n"
    "                  \"1999-12-31T23:59:59-0800\", \"2022-13-32T24:65:90Z\", \"bad 🚀 input\"] {\n"
    "            precondition(tfParseISO(s, style) == (try? style.parse(s)))\n"
    "        }\n"
    "    }\n"
    "}\n";

/* POSIX tests. */
static const char posix_tests[] =
    "@_silgen_name(\"tf_posix_integer\") func plainInt(_ v: Int) -> String\n"
    "@_silgen_name(\"tf_posix_number\") func plainDouble(_ v: Double) -> String\n"
    "@_silgen_name(\"tf_posix_currency\") func plainCents(_ v: Int64) -> String\n"
    "@_silgen_name(\"tf_posix_percent\") func plainBps(_ v: Int64) -> String\n"
    "@_silgen_name(\"tf_posix_bytes\") func plainBytes(_ v: Int64) -> String\n"
    "@_silgen_name(\"tf_posix_duration\") func plainDuration(_ v: Int64) -> String\n"
    "@_silgen_name(\"tf_posix_iso8601\") func plainTimestamp(_ v: Int64) -> String?\n"
    "\n"
    "func testPOSIX() {\n"
    "    func two(_ v: UInt64) -> String { (v < 10 ? \"0\" : \"\") + String(v) }\n"
    "    for i: Int64 in [.min, -86401, -3600, -101, -60, -1, 0, 1, 9, 10, 59, 60, 99, 100, 3599, 3600, 86401, .max] {\n"
    "        let m = i.magnitude\n"
    "        let sign = i < 0 ? \"-\" : \"\"\n"
    "        let fixed = \"\\(m / 100).\\(two(m % 100))\"\n"
    "        precondition(plainInt(Int(i)) == String(i))\n"
    "        precondition(plainCents(i) == sign + \"$\" + fixed)\n"
    "        precondition(plainBps(i) == sign + fixed + \"%\")\n"
    "        precondition(plainBytes(i) == \"\\(i) B\")\n"
    "        precondition(plainDuration(i) == \"\\(sign)\\(m/3600):\\(two(m/60%60)):\\(two(m%60))\")\n"
    "    }\n"
    "    for v: Double in [0, -0.0, -1.5, 1/3, .leastNonzeroMagnitude, .greatestFiniteMagnitude, .infinity, .nan] {\n"
    "        precondition(plainDouble(v) == String(v))\n"
    "    }\n"
    "    precondition(plainTimestamp(-62135596800) == \"0001-01-01T00:00:00Z\")\n"
    "    precondition(plainTimestamp(-1) == \"1969-12-31T23:59:59Z\")\n"
    "    precondition(plainTimestamp(0) == \"1970-01-01T00:00:00Z\")\n"
    "    precondition(plainTimestamp(951782400) == \"2000-02-29T00:00:00Z\")\n"
    "    precondition(plainTimestamp(253402300799) == \"9999-12-31T23:59:59Z\")\n"
    "    for t: Int64 in [.min, -62135596801, 253402300800, .max] { precondition(plainTimestamp(t) == nil) }\n"
    "    let style = Date.ISO8601FormatStyle()\n"
    "    for t: Int64 in [-11676096000, 86_400, 123456789, 1700000000, 2147483648, 4102444800] {\n"
    "        precondition(plainTimestamp(t) == style.format(Date(timeIntervalSince1970: Double(t))))\n"
    "    }\n"
    "}\n";

/* Query tests. */
static const char query_declarations[] =
    "@_silgen_name(\"tf_set_contains\") func member(_ a:CharacterSet, _ x:Unicode.Scalar) -> Bool\n"
    "@_silgen_name(\"tf_set_invert\") func flip(_ a:CharacterSet) -> CharacterSet\n"
    "@_silgen_name(\"tf_set_union\") func merge(_ a:CharacterSet, _ b:CharacterSet) -> CharacterSet\n"
    "@_silgen_name(\"tf_set_intersection\") func inter(_ a:CharacterSet, _ b:CharacterSet) -> CharacterSet\n"
    "@_silgen_name(\"tf_set_alphanumerics\") func alpha() -> CharacterSet\n"
    "@_silgen_name(\"tf_set_whitespace\") func space() -> CharacterSet\n"
    "@_silgen_name(\"tf_set_digits\") func digits() -> CharacterSet\n"
    "@_silgen_name(\"tf_scan_prefix\") func scanPrefix(_ s:String, _ a:CharacterSet) -> String\n"
    "@_silgen_name(\"tf_scan_first\") func scanFirst(_ s:String, _ a:CharacterSet) -> NSRange\n"
    "@_silgen_name(\"tf_components_parse\") func parseC(_ s:String) -> URLComponents?\n"
    "@_silgen_name(\"tf_components_string\") func compString(_ a:URLComponents) -> String?\n"
    "@_silgen_name(\"tf_components_query\") func compQ(_ a:URLComponents) -> String?\n"
    "@_silgen_name(\"tf_components_encoded_query\") func compEQ(_ a:URLComponents) -> String?\n"
    "@_silgen_name(\"tf_components_items\") func compItems(_ a:URLComponents) -> [URLQueryItem]?\n"
    "@_silgen_name(\"tf_components_set_items\") func setItems(_ a:inout URLComponents, _ v:[URLQueryItem]?)\n"
    "@_silgen_name(\"tf_query_item\") func makeItem(_ s:String, _ t:String?) -> URLQueryItem\n"
    "@_silgen_name(\"tf_query_name\") func itemName(_ i:URLQueryItem) -> String\n"
    "@_silgen_name(\"tf_query_value\") func itemValue(_ i:URLQueryItem) -> String?\n"
    "@_silgen_name(\"tf_query_parse\") func decode(_ s:String) -> [URLQueryItem]?\n"
    "@_silgen_name(\"tf_query_encode\") func encode(_ a:[URLQueryItem]) -> String?\n";

static const char query_tests[] =
    "func testQuery() {\n"
    "    let text = \"éĀe\\u{301}🤿中٢3👩🏽‍💻\"\n"
    "    let symbols = CharacterSet(charactersIn: \"🤿٢é \")\n"
    "    let all = merge(symbols, alpha())\n"
    "    precondition(alpha() == .alphanumerics && space() == .whitespacesAndNewlines)\n"
    "    precondition(digits() == .decimalDigits && all == symbols.union(.alphanumerics))\n"
    "    precondition(inter(all, digits()) == all.intersection(.decimalDigits))\n"
    "    precondition(flip(symbols) == symbols.inverted)\n"
    "    for set in [symbols, all, space(), digits(), flip(symbols), CharacterSet()] {\n"
    "        for scalar in text.unicodeScalars { precondition(member(set, scalar) == set.contains(scalar)) }\n"
    "        for s in [\"\", \"🤿٢é +\", \" \\t🌎\", \"0123\", \"e\\u{301}\", text, String(repeating: text, count: 16)] {\n"
    "            let original = s as NSString\n"
    "            precondition(scanFirst(s,set) == original.rangeOfCharacter(from:set))\n"
    "            let stop = original.rangeOfCharacter(from:set.inverted).location\n"
    "            let expected = stop == NSNotFound ? s : original.substring(to:stop)\n"
    "            precondition(scanPrefix(s,set) == expected)\n"
    "        }\n"
    "    }\n"
    "    let keys = [\"a\", \"a\", \"flag\", \"empty\", \"b&\", \"key=\\(text)\", \"\", \"unicode\"]\n"
    "    let values: [String?] = [\"1\", \"2\", nil, \"\", \"1+2 /?\", \" +&=%#\", nil, text]\n"
    "    let items = zip(keys,values).map { makeItem($0,$1) }\n"
    "    let reference = zip(keys,values).map { URLQueryItem(name:$0,value:$1) }\n"
    "    precondition(items == reference)\n"
    "    for i in items.indices { precondition(itemName(items[i]) == keys[i] && itemValue(items[i]) == values[i]) }\n"
    "    var target = URLComponents()\n"
    "    target.queryItems = reference\n"
    "    let encoded = encode(items)\n"
    "    precondition(encoded == target.percentEncodedQuery && decode(encoded!) == items)\n"
    "    for raw in [\"\", \"?\", \"a=b&flag&x=&a=c\", \"n=%2b+y&k=%E2%9C%93\", \"k=%\", \"k=%%#x\", text] {\n"
    "        precondition(decode(raw) == URLComponents(string: \"?\" + raw)?.queryItems)\n"
    "    }\n"
    "    for url in [\"\", \"custom://[\", \"test://unit.invalid/a?flag&foo=one%20two#end\", \"?x=%FF\", text] {\n"
    "        let expected = URLComponents(string: url)\n"
    "        precondition(parseC(url) == expected)\n"
    "        if var copy = parseC(url), var origin = expected {\n"
    "            for new: [URLQueryItem]? in [origin.queryItems, items, [], nil] {\n"
    "                setItems(&copy, new)\n"
    "                origin.queryItems = new\n"
    "                precondition(compString(copy) == origin.string)\n"
    "                precondition(compQ(copy) == origin.query && compEQ(copy) == origin.percentEncodedQuery)\n"
    "                precondition(compItems(copy) == origin.queryItems)\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "}\n";

/* Driver. */
static void test_preflight(void) {
    MeBuilder obj;
    me_init(&obj);
    int text = me_sec(&obj, "__TEXT", "__text", 2, S_REGULAR | S_ATTR_PURE_INSTRUCTIONS);
    me_def_here(&obj, "_tf_query_encode", text, true, false, false);
    assert(!tf_emit_all(&obj, text, "_tf_"));
    assert(!obj.secs[text].len && obj.nsyms == 1);
    int empty = me_sec(&obj, "__DATA", "__bss", 3, S_ZEROFILL);
    assert(!tf_emit_all(&obj, empty, "_tf_"));
    assert(!tf_emit(&obj, empty, "_tf_regex_compile", TF_REGEX_COMPILE));
    assert(!obj.secs[empty].len && obj.nsyms == 1);
    me_free(&obj);
}

/* Compile this file with compiler/text_format_emit.c, then run on arm64.
 * --emit-only leaves the object and Swift client in the build directory. */
int main(int argc, char **argv) {
    test_preflight();
    bool emit_only = argc == 2 && !strcmp(argv[1], "--emit-only");
    assert(argc == 1 || emit_only);
    char temp[] = "text_format.XXXXXX";
    if (!emit_only) assert(mkdtemp(temp) && chdir(temp) == 0);
    MeBuilder obj;
    me_init(&obj);
    obj.subsections_via_symbols = true;
    int text = me_sec(&obj, "__TEXT", "__text", 2,
                      S_REGULAR | S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS);
    assert(!tf_emit(NULL, text, "_bad", TF_REGEX_COMPILE));
    assert(!tf_emit(&obj, -1, "_bad", TF_REGEX_COMPILE));
    assert(!tf_emit(&obj, text, "_bad", TF_COUNT));
    assert(!tf_emit(&obj, text, "", TF_REGEX_COMPILE));
    assert(!tf_name((TfOp)-1) && !tf_name(TF_COUNT));
    assert(!obj.secs[text].len && !obj.nsyms);
    me_undef(&obj, "_tf_regex_compile");
    assert(tf_emit_all(&obj, text, "_tf_"));
    size_t size = obj.secs[text].len;
    assert(size && !tf_emit_all(&obj, text, "_tf_"));
    assert(!tf_emit(&obj, text, "_tf_regex_compile", TF_REGEX_COMPILE));
    assert(obj.secs[text].len == size);
    for (int op = 0; op < TF_COUNT; ++op) {
        char name[128];
        int n = snprintf(name, sizeof(name), "_tf_%s", tf_name((TfOp)op));
        assert(n > 0 && (size_t)n < sizeof(name));
        int idx = me_find_sym(&obj, name);
        assert(idx >= 0 && obj.syms[idx].is_ext && obj.syms[idx].sec_idx == text);
        assert(obj.syms[idx].sec_off < size && !(obj.syms[idx].sec_off & 3));
    }
    assert(me_write_obj(&obj, "Helpers.o", 0x000e0000, 0x001b0000));
    me_free(&obj);
    FILE *f = fopen("Client.swift", "w");
    assert(f && fputs("import Foundation\n", f) >= 0);
    const char *parts[] = {
        regex_tests, regex_checks, string_tests, formatting_tests,
        posix_tests, query_declarations, query_tests
    };
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); ++i) {
        assert(fputs(parts[i], f) >= 0 && fputc('\n', f) != EOF);
    }
    assert(fputs("@main struct Client {\n"
                 "    static func main() throws {\n"
                 "        try autoreleasepool {\n"
                 "            try testRegex()\n"
                 "            try testNativeRegex()\n"
                 "            testString()\n"
                 "            testFormatting()\n"
                 "            testPOSIX()\n"
                 "            testQuery()\n"
                 "        }\n"
                 "        print(\"text_format differential tests passed\")\n"
                 "    }\n"
                 "}\n", f) >= 0 && fclose(f) == 0);
    printf("emitted %d native helpers (%zu bytes)\n", TF_COUNT, size);
    if (emit_only) return 0;
    assert(system("timeout 5 swiftc -parse-as-library -swift-version 6 -warnings-as-errors "
                  "Client.swift Helpers.o -o client") == 0);
    assert(system("timeout 5 ./client") == 0);
    assert(!remove("Helpers.o") && !remove("Client.swift") && !remove("client"));
    assert(!chdir("..") && !rmdir(temp));
    return 0;
}
