/* Derived Encodable and Decodable compared with the reference compiler. See conf_synth_harness.h for how to run it.
 * Every value goes through JSON and property lists, and through an encoder and a decoder that print each call, so
 * that the order of the calls, their names and their keys are compared as well. */

#include "conf_synth.h"

/* A written initializer in a struct takes the place of the memberwise one, a derived one does not. The second version
 * gets it in an extension instead, where it has the effect of a derived one. */
static ConfDerived move_init(DsCtx *c, SourceFile *file, ConfDerived *d) {
    AstDecl *e = ARENA_ALLOC(c->arena, AstDecl);
    e->kind = DECL_EXTENSION;
    e->loc = d->type->loc;
    e->as.type_decl.ext_type = ds_named_type(c, d->type->as.type_decl.name.name, NULL, 0, e->loc);
    ConfDerived moved = { .type = d->type, .where = e, .proto = d->proto }, kept = moved;
    for (uint32_t m = 0; m < d->member_count; m++) {
        conf_add_member(c, d->members[m]->kind == DECL_INIT ? &moved : &kept, d->members[m], d->requirements[m]);
    }
    d->members = kept.members;
    d->requirements = kept.requirements;
    d->member_count = kept.member_count;
    AstDecl **decls = ARENA_ALLOC_N(c->arena, AstDecl *, file->decl_count + 1);
    memcpy(decls, file->decls, sizeof(AstDecl *) * file->decl_count);
    decls[file->decl_count++] = e;
    file->decls = decls;
    return moved;
}

static bool test_synthesize(DsCtx *c, const ConfFacts *f, SourceFile *const *files, uint32_t count,
                            ConfDerivedList *out) {
    c->target = (AvailTarget){.platform = 1, .min_os = 14u << 16, .language_mode = 6};
    bool ok = conf_synthesize(c, f, files, count, out);
    ConfDerived *items = ARENA_ALLOC_N(c->arena, ConfDerived, out->count * 2 + 1);
    uint32_t n = 0, top = files[0]->decl_count;
    for (uint32_t i = 0; i < out->count; i++) {
        ConfDerived *d = &items[n++];
        *d = out->items[i];
        if (d->type->kind != DECL_STRUCT || d->where != d->type || strcmp(d->proto, "Decodable") != 0) continue;
        bool is_top = false;
        for (uint32_t k = 0; k < top; k++) is_top |= files[0]->decls[k] == d->type;
        if (is_top) items[n++] = move_init(c, files[0], d);
    }
    *out = (ConfDerivedList){ .items = items, .count = n, .cap = n };
    return ok;
}

#define conf_synthesize test_synthesize
#include "conf_synth_harness.h"

#define TOOLS \
    "enum Tk {\n" \
    "  struct Stop: Error {}\n" \
    "  nonisolated(unsafe) static var fail = false\n" \
    "  static func path(_ p: [any CodingKey]) -> String {\n" \
    "    p.map { \"\\(type(of: $0)).\\($0.stringValue)/\\($0.intValue.map(String.init) ?? \"-\")\" }.joined(separator: \" \")\n" \
    "  }\n" \
    "  static func show(_ e: any Error) {\n" \
    "    switch e {\n" \
    "    case DecodingError.typeMismatch(let t, let c): print(\"  typeMismatch\", t, \"[\", path(c.codingPath), \"]\", c.debugDescription, c.underlyingError as Any)\n" \
    "    case DecodingError.valueNotFound(let t, let c): print(\"  valueNotFound\", t, \"[\", path(c.codingPath), \"]\", c.debugDescription)\n" \
    "    case DecodingError.keyNotFound(let k, let c): print(\"  keyNotFound\", path([k]), \"[\", path(c.codingPath), \"]\", c.debugDescription)\n" \
    "    case DecodingError.dataCorrupted(let c): print(\"  dataCorrupted [\", path(c.codingPath), \"]\", c.debugDescription)\n" \
    "    case EncodingError.invalidValue(let v, let c): print(\"  invalidValue\", v, \"[\", path(c.codingPath), \"]\", c.debugDescription)\n" \
    "    default: print(\"  error\", e)\n" \
    "    }\n" \
    "  }\n" \
    "  /* `dump` prints addresses for private types. */\n" \
    "  static func tree(_ v: Any) {\n" \
    "    var s = \"\"; dump(v, to: &s)\n" \
    "    print(s.replacingOccurrences(of: \"[$][0-9a-f]+\", with: \"@\", options: .regularExpression), terminator: \"\")\n" \
    "  }\n" \
    "  static func enc<T: Encodable>(_ v: T) {\n" \
    "    let j = JSONEncoder(); j.outputFormatting = [.sortedKeys]\n" \
    "    do { print(\"  json\", String(decoding: try j.encode(v), as: UTF8.self)) } catch { show(error) }\n" \
    "    do { try v.encode(to: TraceEncoder(codingPath: [])) } catch { show(error) }\n" \
    "  }\n" \
    "  static func dec<T: Decodable>(_ t: T.Type, _ text: String) {\n" \
    "    print(\" \", text)\n" \
    "    do { let v = try JSONDecoder().decode(t, from: Data(text.utf8)); Tk.tree(v) } catch { show(error) }\n" \
    "  }\n" \
    "  static func both<T: Codable>(_ v: T) {\n" \
    "    enc(v)\n" \
    "    do { Tk.tree(try JSONDecoder().decode(T.self, from: JSONEncoder().encode(v))) } catch { show(error) }\n" \
    "    let p = PropertyListEncoder(); p.outputFormat = .xml\n" \
    "    do { let d = try p.encode(v); print(String(decoding: d, as: UTF8.self)); Tk.tree(try PropertyListDecoder().decode(T.self, from: d)) } catch { show(error) }\n" \
    "  }\n" \
    "  static func trace<T: Decodable>(_ t: T.Type, _ keys: [String] = []) {\n" \
    "    do { Tk.tree(try T(from: TraceDecoder(codingPath: [], keys: keys))) } catch { show(error) }\n" \
    "  }\n" \
    "}\n"

#define TRACE \
    "struct TraceEncoder: Encoder {\n" \
    "  var codingPath: [any CodingKey]; var userInfo: [CodingUserInfoKey: Any] { [:] }\n" \
    "  func container<K: CodingKey>(keyedBy t: K.Type) -> KeyedEncodingContainer<K> {\n" \
    "    print(\"  container\", t, Tk.path(codingPath)); return KeyedEncodingContainer(TraceKeyed<K>(codingPath: codingPath))\n" \
    "  }\n" \
    "  func unkeyedContainer() -> any UnkeyedEncodingContainer { fatalError() }\n" \
    "  func singleValueContainer() -> any SingleValueEncodingContainer { fatalError() }\n" \
    "}\n" \
    "struct TraceKeyed<K: CodingKey>: KeyedEncodingContainerProtocol {\n" \
    "  var codingPath: [any CodingKey]\n" \
    "  mutating func encodeNil(forKey k: K) throws { print(\"  encodeNil\", Tk.path([k])) }\n" \
    "  mutating func encode<T: Encodable>(_ v: T, forKey k: K) throws { print(\"  encode\", T.self, Tk.path([k])) }\n" \
    "  mutating func encodeIfPresent<T: Encodable>(_ v: T?, forKey k: K) throws { print(\"  encodeIfPresent\", T.self, v != nil, Tk.path([k])) }\n" \
    "  mutating func nestedContainer<N: CodingKey>(keyedBy t: N.Type, forKey k: K) -> KeyedEncodingContainer<N> {\n" \
    "    print(\"  nestedContainer\", t, Tk.path([k])); return KeyedEncodingContainer(TraceKeyed<N>(codingPath: codingPath + [k]))\n" \
    "  }\n" \
    "  mutating func nestedUnkeyedContainer(forKey k: K) -> any UnkeyedEncodingContainer { fatalError() }\n" \
    "  mutating func superEncoder() -> any Encoder { print(\"  superEncoder\"); return TraceEncoder(codingPath: codingPath) }\n" \
    "  mutating func superEncoder(forKey k: K) -> any Encoder { print(\"  superEncoder\", Tk.path([k])); return TraceEncoder(codingPath: codingPath) }\n" \
    "}\n" \
    "struct TraceDecoder: Decoder {\n" \
    "  var codingPath: [any CodingKey]; var keys: [String]; var userInfo: [CodingUserInfoKey: Any] { [:] }\n" \
    "  func container<K: CodingKey>(keyedBy t: K.Type) throws -> KeyedDecodingContainer<K> {\n" \
    "    print(\"  container\", t, Tk.path(codingPath)); return KeyedDecodingContainer(TraceSource<K>(codingPath: codingPath, keys: keys))\n" \
    "  }\n" \
    "  func unkeyedContainer() throws -> any UnkeyedDecodingContainer { throw CancellationError() }\n" \
    "  func singleValueContainer() throws -> any SingleValueDecodingContainer { throw CancellationError() }\n" \
    "}\n" \
    "struct TraceSource<K: CodingKey>: KeyedDecodingContainerProtocol {\n" \
    "  var codingPath: [any CodingKey]; var keys: [String]\n" \
    "  var allKeys: [K] { print(\"  allKeys\"); return keys.compactMap { K(stringValue: $0) } }\n" \
    "  func contains(_ k: K) -> Bool { print(\"  contains\", Tk.path([k])); return true }\n" \
    "  func decodeNil(forKey k: K) throws -> Bool { print(\"  decodeNil\", Tk.path([k])); return false }\n" \
    "  func make<T: Decodable>(_ t: T.Type, _ k: K) throws -> T {\n" \
    "    if let v = 7 as? T { return v }; if let v = \"s\" as? T { return v }; if let v = 1.5 as? T { return v }; if let v = true as? T { return v }\n" \
    "    if let v = [1, 2] as? T { return v }\n" \
    "    return try T(from: TraceDecoder(codingPath: codingPath + [k], keys: keys))\n" \
    "  }\n" \
    "  func decode<T: Decodable>(_ t: T.Type, forKey k: K) throws -> T { print(\"  decode\", t, Tk.path([k])); return try make(t, k) }\n" \
    "  func decodeIfPresent<T: Decodable>(_ t: T.Type, forKey k: K) throws -> T? { print(\"  decodeIfPresent\", t, Tk.path([k])); return try make(t, k) }\n" \
    "  func nestedContainer<N: CodingKey>(keyedBy t: N.Type, forKey k: K) throws -> KeyedDecodingContainer<N> {\n" \
    "    print(\"  nestedContainer\", t, Tk.path([k])); return KeyedDecodingContainer(TraceSource<N>(codingPath: codingPath + [k], keys: keys))\n" \
    "  }\n" \
    "  func nestedUnkeyedContainer(forKey k: K) throws -> any UnkeyedDecodingContainer { throw CancellationError() }\n" \
    "  func superDecoder() throws -> any Decoder { print(\"  superDecoder\"); return TraceDecoder(codingPath: codingPath, keys: keys) }\n" \
    "  func superDecoder(forKey k: K) throws -> any Decoder { print(\"  superDecoder\", Tk.path([k])); return TraceDecoder(codingPath: codingPath, keys: keys) }\n" \
    "}\n"

static const ConfCase k_cases[] = {
    { .name = "tools", .decls = TOOLS, .body = "print(\"tools\")", .import = "Foundation" },
    { .name = "trace", .decls = TRACE, .body = "print(\"trace\")" },
    { .name = "simple",
      .decls = "struct S1: Codable { var a: Int; let b: String; var c: Double; var d: Bool; var e: [Int]; var f: [String: Int] }",
      .body = "Tk.both(S1(a: 1, b: \"x\", c: 2.5, d: true, e: [1, 2], f: [\"k\": 3]))\n"
              "Tk.trace(S1.self)\n"
              "Tk.dec(S1.self, \"{}\")\nTk.dec(S1.self, \"[]\")\nTk.dec(S1.self, \"null\")\nTk.dec(S1.self, \"{\\\"a\\\":\")\n"
              "Tk.dec(S1.self, \"{\\\"a\\\":null}\")\nTk.dec(S1.self, \"{\\\"a\\\":\\\"x\\\"}\")\nTk.dec(S1.self, \"{\\\"a\\\":1.5}\")\n"
              "Tk.dec(S1.self, \"{\\\"a\\\":1,\\\"b\\\":\\\"x\\\",\\\"c\\\":1,\\\"d\\\":true,\\\"e\\\":[1,\\\"q\\\"]}\")\n"
              "Tk.dec(S1.self, \"{\\\"a\\\":1,\\\"b\\\":\\\"x\\\",\\\"c\\\":1,\\\"d\\\":true,\\\"e\\\":[1],\\\"f\\\":{\\\"z\\\":null},\\\"more\\\":1}\")",
      .has = { "private enum CodingKeys", "case a", "self.a = try container.decode(Int.self, forKey: CodingKeys.a)" } },
    { .name = "empty", .decls = "struct S2: Codable {}\nfinal class S2C: Codable { init() {} }",
      .body = "Tk.both(S2())\nTk.trace(S2.self)\nTk.dec(S2.self, \"[]\")\nTk.dec(S2.self, \"3\")\nTk.enc(S2C())" },
    { .name = "optionals",
      .decls = "struct S3: Codable { var a: Int?; let b: String?; var c: Int! ; var d: Optional<Int>; var e: Int??; var f: [Int?]; var g: Swift.Optional<Bool>\n"
               "  var h: Int? = 3 }",
      .body = "Tk.both(S3(a: nil, b: nil, c: nil, d: nil, e: nil, f: [nil, 1], g: nil, h: nil))\n"
              "Tk.both(S3(a: 1, b: \"b\", c: 2, d: 3, e: 4, f: [], g: true))\nTk.enc(S3(a: 1, b: \"b\", c: 2, d: 3, e: .some(nil), f: [], g: true))\n"
              "Tk.trace(S3.self)\nTk.dec(S3.self, \"{\\\"f\\\":[]}\")\nTk.dec(S3.self, \"{\\\"f\\\":[],\\\"a\\\":null,\\\"e\\\":null}\")\n"
              "Tk.dec(S3.self, \"{\\\"f\\\":[],\\\"b\\\":3}\")\nTk.dec(S3.self, \"{\\\"f\\\":[],\\\"e\\\":\\\"z\\\"}\")",
      .has = { "decodeIfPresent(Int?.self", "encodeIfPresent(self.g", "decodeIfPresent(Bool.self" } },
    { .name = "initial_values",
      .decls = "struct S4: Codable { let a = 5; var b = 6; let c: Int? = nil; var d = \"s\"; var e = [1, 2]; let f: Int; var g = true; var h = 2.5 }",
      .body = "Tk.both(S4(b: 1, f: 2))\nTk.trace(S4.self)\nTk.dec(S4.self, \"{\\\"f\\\":1}\")\n"
              "Tk.dec(S4.self, \"{\\\"a\\\":\\\"bad\\\",\\\"b\\\":1,\\\"d\\\":\\\"\\\",\\\"e\\\":[],\\\"f\\\":1,\\\"g\\\":false,\\\"h\\\":0}\")",
      .hasnt = { "self.a = ", "self.c = " } },
    { .name = "ignored",
      .decls = "struct S5: Codable { var a: Int; lazy var b = 3; var c: Int { a * 2 }; static let d = 4; static var e: Int { 5 }\n"
               "  var f: Int { didSet { print(\"set\") } }; var g: Int { get { 1 } set {} }; func h() {} }",
      .body = "Tk.both(S5(a: 1, f: 2))\nTk.trace(S5.self)", .hasnt = { "self.b", "self.c", "case d", "self.g" } },
    { .name = "several_in_one",
      .decls = "struct S6: Codable { var a, b: Int; var (c, d): (Int, String) = (1, \"x\"); let e: Int, f = 3; var g, h: String? }",
      .body = "Tk.both(S6(a: 1, b: 2, c: 3, d: \"d\", e: 4, g: \"g\"))\nTk.trace(S6.self)", .hasnt = { "self.f = " } },
    { .name = "words",
      .decls = "struct S7: Codable { var `default`: Int; var `self`: Int; var `init`: Int; var `Type`: Int; var container: Int; var encoder: Int; var decoder: Int; var `class`: Int; var `Protocol`: Int }",
      .body = "Tk.enc(S7(default: 1, self: 2, init: 3, Type: 4, container: 5, encoder: 6, decoder: 7, class: 8, Protocol: 9))\nTk.trace(S7.self)" },
    { .name = "written_keys",
      .decls = "struct S8: Codable { var a: Int = 1; var b: Int = 2; let k = 9; var n: String? = \"q\"; var o: Int?\n"
               "  enum CodingKeys: String, CodingKey { case k, b, a = \"x\"; static let z = 1; var more: Int { 1 } } }\n"
               "struct S8B: Codable { var a: Int; enum K: String, CodingKey { case a = \"A\" }; typealias CodingKeys = K }\n"
               "struct S8C: Codable { var a: Int; var b: String; private enum CodingKeys: Int, CodingKey { case a = 7, b } }\n"
               "struct S8D: Encodable { var a: Int; var b: Int; enum CodingKeys: CodingKey { case b } }\n"
               "struct S8E: Codable { let a: Int = 1; var c = 3; enum CodingKeys: CodingKey { case a } }",
      .body = "Tk.both(S8())\nTk.trace(S8.self)\nTk.both(S8B(a: 1))\nTk.trace(S8B.self)\nTk.dec(S8B.self, \"{\\\"a\\\":1}\")\n"
              "Tk.both(S8C(a: 1, b: \"b\"))\nTk.trace(S8C.self)\nTk.enc(S8D(a: 1, b: 2))\nTk.both(S8E())\nTk.trace(S8E.self)",
      .hasnt = { "enum CodingKeys", "self.o" } },
    { .name = "one_by_hand",
      .decls = "struct S9: Codable { var a: Int; func encode(to encoder: any Encoder) throws { print(\"by hand\") } }\n"
               "struct S9B: Codable { var a: Int; init(from decoder: any Decoder) throws { a = 3 } }\n"
               "struct S9C: Codable { var a: Int\n  init(a: Int) { self.a = a }\n  init(from decoder: any Decoder) throws { a = try decoder.container(keyedBy: CodingKeys.self).decode(Int.self, forKey: .a) + 100 } }\n"
               "struct S9D { var a: Int }\nextension S9D: Codable { func encode(to encoder: any Encoder) throws { print(\"by hand\") } }",
      .body = "Tk.trace(S9.self)\nTk.trace(S9B.self)\nTk.enc(S9C(a: 1))\nTk.trace(S9C.self)\nTk.trace(S9D.self)\nTk.dec(S9C.self, \"{\\\"a\\\":1}\")" },
    { .name = "one_only", .decls = "struct S10: Encodable { var a: Int; let z = 4 }\nstruct S10B: Decodable { var a: Int; let z = 4 }",
      .body = "Tk.enc(S10(a: 1))\nTk.trace(S10B.self)" },
    { .name = "generic",
      .decls = "struct S11<T: Codable, U>: Codable where U: Codable { var t: T; var u: [U]; var o: T?; var m: [String: U] }\n"
               "struct S11B<T> { var t: T; var n: T? }\nextension S11B: Codable where T: Codable {}\n"
               "struct S11C<T> { var t: T }\nextension S11C: Encodable where T: Encodable {}\n"
               "struct S11D<T> { var t: T; enum CodingKeys: String, CodingKey { case t = \"TT\" } }\n"
               "extension S11D: Encodable where T: Encodable {}\nextension S11D: Decodable where T: Decodable {}\n"
               "enum S11E<T: Codable>: Codable { case some(T), none, two(a: T, T?) }",
      .body = "Tk.both(S11(t: 1, u: [\"a\"], o: nil, m: [:]))\nTk.both(S11(t: Int?.none, u: [1], o: 3, m: [\"q\": 2]))\nTk.trace(S11<Int, String>.self)\n"
              "Tk.dec(S11<Int?, Int>.self, \"{\\\"u\\\":[],\\\"m\\\":{}}\")\nTk.dec(S11<Int?, Int>.self, \"{\\\"t\\\":null,\\\"u\\\":[],\\\"m\\\":{}}\")\n"
              "Tk.both(S11B(t: 1, n: 2))\nTk.trace(S11B<Int>.self)\nTk.enc(S11C(t: \"x\"))\nTk.both(S11D(t: 5))\nTk.both(S11E<Int>.some(1))\n"
              "Tk.both(S11E<Int>.none)\nTk.both(S11E<Int>.two(a: 1, nil))\nTk.trace(S11E<Int>.self, [\"two\"])\nTk.dec(S11E<Int>.self, \"{}\")" },
    { .name = "optional_by_another_name",
      .decls = "struct S40B<T: Codable>: Codable { var a: Optional<T>; var m: T }\n"
               "struct S42<T: Codable> { struct In: Codable { var t: T; var n = 1; init(t: T) { self.t = t } }; enum E: Codable { case a(T), b(t: T?) } }\n"
               "struct S43: Codable, ExpressibleByNilLiteral { init(nilLiteral: ()) {} }\nstruct S43B: Codable { var a: S43; init(a: S43) { self.a = a } }",
      .body = "Tk.both(S40B(a: 1, m: 2))\n"
              "Tk.both(S42<Int?>.In(t: nil))\nTk.both(S42<Int>.In(t: 4))\nTk.trace(S42<Int>.In.self)\nTk.both(S42<Int?>.E.a(nil))\nTk.both(S42<Int?>.E.b(t: nil))\n"
              "Tk.both(S43B(a: nil))" },
    { .name = "access",
      .decls = "private struct S12: Codable { var a: Int }\npublic struct S12B: Codable { public var a: Int }\nfileprivate enum S12C: Codable { case a(Int) }\n"
               "@frozen public struct S12D: Codable { public var a: Int }\n@usableFromInline struct S12E: Codable { var a: Int }\n"
               "struct S12F { fileprivate struct In: Codable { private var a = 1; fileprivate var b = Sib(s: 1); init() {} }\n  struct Sib: Codable { var s: Int; init(s: Int) { self.s = s } } }\n"
               "public struct S12G {}\npublic extension S12G { struct S12In: Codable { var a = 1; init() {} } }",
      .body = "Tk.both(S12(a: 1))\nTk.both(S12B(a: 1))\nTk.both(S12C.a(1))\nTk.both(S12D(a: 1))\nTk.both(S12E(a: 1))\nTk.both(S12F.In())\nTk.both(S12G.S12In())",
      .has = { "public func encode", "fileprivate init(from", "@usableFromInline" } },
    { .name = "references",
      .decls = "final class S13T: Codable { var n = 1; init() {} }\nstruct S13: Codable { weak var w: S13T?; unowned var u: S13T }",
      .body = "let t = S13T()\nTk.enc(S13(w: t, u: t))\nTk.enc(S13(w: nil, u: t))" },
    { .name = "classes",
      .decls = "class C1: Codable { var a: Int = 0; let b: String; init(b: String) { self.b = b } }\n"
               "class C1S: C1 { var c: Int = 4 }\n"
               "final class C2: Codable { var a: Int; init(a: Int) { self.a = a } }\n"
               "open class C3: Codable { public var a: Int; public init() { a = 1 } }\n"
               "class C4 { var p = 1; init() { print(\"super init\") } }\nclass C4S: C4, Encodable { var c: Int = 2; override init() { super.init() } }\n"
               "class C5: Encodable { var c: Int = 1 }\n"
               "final class C6 { var a = 1; var b: Int? }\nextension C6: Encodable {}\n"
               "class C7<T: Codable>: Codable { var t: T; init(t: T) { self.t = t } }",
      .body = "Tk.both(C1(b: \"b\"))\nTk.enc(C1S(b: \"q\"))\nTk.dec(C1S.self, \"{\\\"a\\\":1,\\\"b\\\":\\\"x\\\",\\\"c\\\":9}\")\nTk.both(C2(a: 3))\n"
              "Tk.both(C3())\nTk.enc(C4S())\nTk.enc(C5())\nTk.enc(C6())\nTk.both(C7(t: 4))\nTk.dec(C2.self, \"{}\")",
      .has = { "required init(from", "public required init(from", "open func encode" } },
    { .name = "half_inherited",
      .decls = "class C9: Decodable { var c: Int = 1 }\nclass C9S: C9, Encodable { var d: Int = 3; enum CodingKeys: CodingKey { case d } }",
      .body = "do { let v = try JSONDecoder().decode(C9S.self, from: Data(\"{\\\"c\\\":8}\".utf8)); Tk.enc(v); Tk.tree(v) } catch { Tk.show(error) }" },
    { .name = "superclasses",
      .decls = "class C20 { init() throws { print(\"throwing init\"); if Tk.fail { throw Tk.Stop() } } }\nclass C20S: C20, Decodable { var d: Int = 0 }\n"
               "class C21 { var p = 1; init() { print(\"plain init\") } }\nclass C21M: C21 {}\nfinal class C21S: C21M, Codable { var d: Int; init(d: Int) { self.d = d; super.init() } }\n"
               "class C22: NSObject, Codable { var c: Int = 2; let t: String; init(t: String) { self.t = t } }\n"
               "protocol P23 {}\nclass C23: P23, Codable { var c = 1; init() {} }\nclass C24: Codable, P23 { var c = 1; init() {} }",
      .body = "Tk.dec(C20S.self, \"{\\\"d\\\":4}\")\nTk.fail = true\nTk.dec(C20S.self, \"{\\\"d\\\":4}\")\nTk.fail = false\nTk.both(C21S(d: 6))\n"
              "Tk.enc(C22(t: \"x\"))\nTk.dec(C22.self, \"{\\\"c\\\":1}\")\nTk.both(C23())\nTk.both(C24())\nprint(C22(t: \"a\") == C22(t: \"a\"))",
      .has = { "try super.init()" } },
    { .name = "two_conditions",
      .decls = "struct S30<T> { var t: T; var n = 3 }\nextension S30: Encodable where T: Encodable {}\nextension S30: Decodable where T: Decodable {}\n"
               "enum E30<T> { case a(T), b(x: T, Int) }\nextension E30: Encodable where T: Encodable {}\nextension E30: Decodable where T: Decodable {}\n"
               "struct S31 { struct In<T> { var t: [T] } }\nextension S31.In: Codable where T: Codable {}",
      .body = "Tk.both(S30(t: 1))\nTk.both(S30(t: \"q\", n: 4))\nTk.both(E30.a(2))\nTk.both(E30.b(x: \"s\", 5))\nTk.trace(E30<Int>.self, [\"b\"])\nTk.both(S31.In(t: [1, 2]))" },
    { .name = "known_types",
      .decls = "protocol P32: Codable, Sendable {}\nstruct S32A: P32 { var a = 1 }\ntypealias S32T = S32A\nenum S32K: String, Codable { case k }\n"
               "struct S32: Codable { var a: S32A; var b: S32T; var c: S32K? }",
      .body = "Tk.both(S32(a: S32A(), b: S32A(a: 2), c: .k))" },
    { .name = "outer_access",
      .decls = "public struct S33 {}\npublic extension S33 { enum In: Codable { case a(Int) }; struct Pr: Codable { var a = 1; init() {} } }\n"
               "struct S34 {}\nprivate extension S34 { struct In: Codable { var a = 1; init() {} } }",
      .body = "Tk.both(S33.In.a(1))\nTk.both(S33.Pr())\nTk.both(S34.In())",
      .has = { "public func encode", "public init(from", "fileprivate func encode" } },
    { .name = "extensions",
      .decls = "struct S14 { var a: Int; var b: String? }\nextension S14: Codable {}\n"
               "struct S14B { var a: Int }\nextension S14B: Codable { enum CodingKeys: String, CodingKey { case a = \"AAA\" } }\n"
               "struct S14C { var a: Int; private enum CodingKeys: CodingKey { case a } }\nextension S14C: Encodable {}\nextension S14C: Decodable {}\n"
               "struct S14D { var a: Int }\nextension S14D: Encodable {}\nextension S14D: Decodable {}\n"
               "enum S14E { case a(Int) }\nextension S14E: Codable {}",
      .body = "Tk.both(S14(a: 1, b: nil))\nTk.both(S14B(a: 1))\nTk.both(S14C(a: 1))\nTk.both(S14D(a: 1))\nTk.both(S14E.a(1))" },
    { .name = "plain_enums",
      .decls = "enum E1: Codable { case a, b, `default`, `self` }\nenum E1B: Codable { case only }\nenum E1C: Encodable { case a, b }\nenum E1D: Decodable { case a, b }",
      .body = "Tk.both(E1.a)\nTk.both(E1.b)\nTk.both(E1.default)\nTk.both(E1.`self`)\nTk.both(E1B.only)\nTk.enc(E1C.b)\nTk.trace(E1D.self, [\"b\"])\n"
              "Tk.trace(E1.self, [])\nTk.trace(E1.self, [\"a\", \"b\"])\nTk.dec(E1.self, \"{}\")\nTk.dec(E1.self, \"{\\\"zz\\\":{}}\")\n"
              "Tk.dec(E1.self, \"{\\\"a\\\":{},\\\"b\\\":{}}\")\nTk.dec(E1.self, \"{\\\"a\\\":{},\\\"zz\\\":{}}\")\nTk.dec(E1.self, \"{\\\"a\\\":null}\")\n"
              "Tk.dec(E1.self, \"{\\\"a\\\":3}\")\nTk.dec(E1.self, \"\\\"a\\\"\")\nTk.dec(E1.self, \"{\\\"a\\\":{\\\"more\\\":1}}\")" },
    { .name = "enums",
      .decls = "enum E2: Codable { case x(Int), y(a: String, _: Int?, b: Double), z, `default`(Int), u(o: Int!), fooBar(q: [Int]), URL(String), w(_ q: Int, Int), `self`(`self`: Int), _x(Int) }",
      .body = "Tk.both(E2.x(1))\nTk.both(E2.y(a: \"s\", nil, b: 1.5))\nTk.both(E2.y(a: \"s\", 2, b: 1.5))\nTk.both(E2.z)\nTk.both(E2.default(3))\nTk.both(E2.u(o: nil))\n"
              "Tk.both(E2.u(o: 4))\nTk.both(E2.fooBar(q: [1]))\nTk.both(E2.URL(\"u\"))\nTk.both(E2.w(1, 2))\nTk.both(E2.`self`(self: 3))\nTk.both(E2._x(1))\n"
              "Tk.trace(E2.self, [\"y\"])\nTk.trace(E2.self, [\"w\"])\nTk.dec(E2.self, \"{\\\"x\\\":{}}\")\nTk.dec(E2.self, \"{\\\"x\\\":{\\\"_0\\\":\\\"s\\\"}}\")\n"
              "Tk.dec(E2.self, \"{\\\"x\\\":{\\\"_0\\\":null}}\")\nTk.dec(E2.self, \"{\\\"y\\\":{\\\"a\\\":\\\"s\\\",\\\"b\\\":1}}\")\nTk.dec(E2.self, \"{\\\"u\\\":{}}\")\nTk.dec(E2.self, \"{\\\"y\\\":[1]}\")",
      .has = { "enum XCodingKeys", "enum FooBarCodingKeys", "enum URLCodingKeys", "case _1" } },
    { .name = "enum_keys",
      .decls = "enum E3: Codable { case a(x: Int, y: String), b, c(Int)\n"
               "  enum CodingKeys: String, CodingKey { case a = \"AA\", c, b }\n  enum ACodingKeys: String, CodingKey { case y, x = \"XX\" } }\n"
               "enum E3B: Codable { case a(Int), b(String, z: Int); enum CodingKeys: CodingKey { case a } }\n"
               "enum E3C: Codable { case a(b: Int, c: Int = 4, Int?); enum ACodingKeys: CodingKey { case _2, b } }\n"
               "struct E3N {}\nenum E3E: Codable { case a(b: Int, c: E3N = E3N()), n(E3N); enum CodingKeys: CodingKey { case a }; enum ACodingKeys: CodingKey { case b } }\n"
               "enum E3F: Encodable { case a, b; enum CodingKeys: CodingKey {} }\n"
               "enum E3G: Codable { case \xC3\xA9t\xC3\xA9(Int); @available(macOS 14, *) case new(Int); @available(*, deprecated) case old }\n"
               "enum E3D: Encodable { case a(b: Int, c: Int); enum ACodingKeys: CodingKey { case c } }",
      .body = "Tk.both(E3.a(x: 1, y: \"y\"))\nTk.both(E3.b)\nTk.both(E3.c(4))\nTk.trace(E3.self, [\"AA\"])\nTk.dec(E3.self, \"{\\\"a\\\":{}}\")\n"
              "Tk.both(E3B.a(1))\nTk.enc(E3B.b(\"q\", z: 1))\nTk.enc([\"k\": [E3B.b(\"q\", z: 1)]])\nTk.dec(E3B.self, \"{\\\"b\\\":{}}\")\n"
              "Tk.both(E3C.a(b: 1, c: 2, 3))\nTk.trace(E3C.self, [\"a\"])\nTk.enc(E3D.a(b: 1, c: 2))\n"
              "Tk.both(E3E.a(b: 1))\nTk.enc(E3E.n(E3N()))\nTk.enc(E3F.a)\nTk.both(E3G.\xC3\xA9t\xC3\xA9(1))\nTk.both(E3G.new(1))\nTk.both(E3G.old)" },
    { .name = "recursive",
      .decls = "indirect enum E4: Codable { case leaf(Int), node(E4, E4) }\nenum E4B: Codable { case end; indirect case next(Int, E4B) }\nstruct E4C: Codable { var kids: [E4C]; var e: E4? }",
      .body = "Tk.both(E4.node(.leaf(1), .node(.leaf(2), .leaf(3))))\nTk.both(E4B.next(1, .next(2, .end)))\nTk.both(E4C(kids: [E4C(kids: [], e: nil)], e: .leaf(1)))\n"
              "Tk.dec(E4.self, \"{\\\"node\\\":{\\\"_0\\\":{\\\"leaf\\\":{\\\"_0\\\":1}},\\\"_1\\\":{\\\"leaf\\\":{\\\"_0\\\":\\\"x\\\"}}}}\")" },
    { .name = "raw_values",
      .decls = "enum E5: String, Codable { case a, b = \"B\" }\nenum E5B: Int, Codable { case a, b }\nstruct E5C: RawRepresentable, Codable { var rawValue: Int }\n"
               "struct E5D: OptionSet, Codable { let rawValue: Int }\nstruct E5E: Codable { var e: E5; var f: E5B?; var g: E5C; var h: E5D }",
      .body = "Tk.both(E5E(e: .b, f: .a, g: E5C(rawValue: 4), h: E5D(rawValue: 3)))\nTk.dec([E5].self, \"[\\\"a\\\",\\\"zz\\\"]\")\nTk.dec([E5B].self, \"[1,5]\")\nTk.dec([E5].self, \"[1]\")",
      .hasnt = { "E5: En", "E5: De", "E5B: En", "E5B: De", "E5C: En", "E5C: De", "E5D: En", "E5D: De" } },
    { .name = "hidden_names",
      .decls = "struct S15: Codable { struct ArraySlice {}; protocol CodingKey {}; var a: Int }\n"
               "enum E15: Codable { struct ArraySlice {}; case a(Int), b }",
      .body = "Tk.both(S15(a: 1))\nTk.both(E15.a(2))\nTk.dec(E15.self, \"{}\")" },
    { .name = "isolation",
      .decls = "@MainActor struct S16: Codable { var a: Int }\n@MainActor enum E16: Codable { case a(Int) }\n"
               "@MainActor final class C16: Codable { let a: Int; nonisolated init(a: Int) { self.a = a } }",
      .body = "Tk.both(S16(a: 1))\nTk.both(E16.a(1))\nTk.both(C16(a: 1))",
      .has = { "nonisolated func encode", "nonisolated init(from" } },
    { .name = "nonisolated_conformance",
      .decls = "struct S17: nonisolated Decodable { let a: Int }\n"
               "struct S18: nonisolated Codable { let a: Int }\n"
               "struct S19: Encodable, nonisolated Decodable { let a: Int }\n"
               "struct S20 { let a: Int }\nextension S20: nonisolated Decodable {}\n"
               "struct S21 { let a: Int }\nnonisolated extension S21: Decodable {}",
      .body = "Tk.dec(S17.self, \"{\\\"a\\\":1}\")\nTk.both(S18(a: 1))\nTk.both(S19(a: 1))\n"
              "Tk.dec(S20.self, \"{\\\"a\\\":1}\")\nTk.dec(S21.self, \"{\\\"a\\\":1}\")",
      .has = { "nonisolated init(from", "nonisolated func encode" } },
};

static const ConfRefusal k_refusals[] = {
    { .name = "key_without_property", .decls = "struct R1: Codable { var a: Int; enum CodingKeys: CodingKey { case a, zz } }", .why = "`zz` matches nothing" },
    { .name = "no_key_no_value", .decls = "struct R2: Codable { var a: Int; var b: Int; enum CodingKeys: CodingKey { case a } }", .why = "`b` has no key" },
    { .name = "no_key_let_optional", .decls = "struct R3: Decodable { var a: Int; let b: Int?; enum CodingKeys: CodingKey { case a } }", .why = "`b` has no key" },
    { .name = "keys_are_no_enum", .decls = "struct R4: Codable { var a: Int; struct CodingKeys {} }", .why = "is no enum" },
    { .name = "keys_are_no_keys", .decls = "struct R5: Codable { var a: Int; enum CodingKeys: String { case a } }", .why = "CodingKey" },
    { .name = "keys_elsewhere", .decls = "enum R6K: CodingKey { case a }\nstruct R6: Codable { var a: Int; typealias CodingKeys = R6K }", .why = "which enum" },
    { .name = "keys_in_if", .decls = "struct R7: Codable { var a: Int; enum CodingKeys: CodingKey { case a\n#if DEBUG\ncase b\n#endif\n} }", .why = "#if" },
    { .name = "function", .decls = "struct R8: Codable { var a: () -> Void }", .why = "cannot be encoded" },
    { .name = "tuple", .decls = "struct R9: Codable { var a: (Int, Int) }", .why = "cannot be encoded" },
    { .name = "not_codable", .decls = "struct S99 { var a: Int }\nstruct R10: Codable { var a: S99 }", .why = "is not Encodable" },
    { .name = "unknown_type", .decls = "struct R11: Codable { var a: Mystery }", .why = "is an optional" },
    { .name = "alias_of_optional", .decls = "typealias R12O = Int?\nstruct R12: Codable { var a: R12O }", .why = "is an optional" },
    { .name = "no_type", .decls = "struct R13: Codable { var a = make() }", .why = "is not known" },
    { .name = "wrapper", .decls = "@propertyWrapper struct R14W<T: Codable>: Codable { var wrappedValue: T }\nstruct R14: Codable { @R14W var a: Int }", .why = "wrapper" },
    { .name = "extension_of_class", .decls = "class R15 { var a = 1 }\nextension R15: Decodable {}", .why = "in an extension" },
    { .name = "superclass_two_inits", .decls = "class S97 { init(a: Int = 1) {} }\nclass R33: S97, Decodable { var d: Int = 1 }", .why = "`init()` of the superclass" },
    { .name = "other_superclass", .decls = "class R35: Mystery, Encodable { var c: Int = 2 }", .why = "" },
    { .name = "fixed_parameter", .decls = "struct R36<T> { var a: T }\nextension R36: Encodable where T == Int? {}", .why = "is an optional" },
    { .name = "half_without_keys", .decls = "class C97: Decodable { var c: Int = 1 }\nclass R34: C97, Encodable { var d: Int = 3 }", .why = "no written keys" },
    { .name = "enum_without_cases", .decls = "enum R16: Codable {}", .why = "without cases" },
    { .name = "same_keys_name", .decls = "enum R17: Codable { case a, a(Int) }", .why = "ACodingKeys" },
    { .name = "same_capital", .decls = "enum R18: Codable { case foo(x: Int), Foo(y: Int) }", .why = "FooCodingKeys" },
    { .name = "same_label", .decls = "enum R19: Codable { case a(Int, _0: Int) }", .why = "have the key" },
    { .name = "no_case_with_key", .decls = "enum R20: Codable { case a, b; enum CodingKeys: CodingKey {} }", .why = "no case has a key" },
    { .name = "default_before_value", .decls = "enum R20B: Decodable { case a(Int = 1, Int); enum ACodingKeys: CodingKey { case _1 } }", .why = "without a label" },
    { .name = "case_key_unknown", .decls = "enum R21: Codable { case a(b: Int); enum ACodingKeys: CodingKey { case c } }", .why = "`c` matches nothing" },
    { .name = "value_without_key", .decls = "enum R22: Decodable { case a(b: Int, c: Int); enum ACodingKeys: CodingKey { case c } }", .why = "no default value" },
    { .name = "unavailable_case", .decls = "enum R23: Codable { case a; @available(*, unavailable) case b }", .why = "unavailable" },
    { .name = "nested_extension", .decls = "struct R25 { struct S98: Codable { var a: Int }; struct In { var s: S98 } }\nextension R25.In: Codable {}", .why = "may not see" },
    { .name = "hides_the_module", .decls = "struct R27: Codable { enum Swift {}; var a: Int }", .why = "module" },
    { .name = "isolated_variable", .decls = "@MainActor class R28: Codable { var a = 1 }", .why = "global actor" },
    { .name = "isolated_by_a_small_letter",
      .decls = "@globalActor actor photoActor { static let shared = photoActor() }\n@photoActor class R28b: Codable { var a = 1 }",
      .why = "global actor" },
    { .name = "isolated_conformance", .decls = "@MainActor class R29: @MainActor Codable { var a = 1 }", .why = "global actor" },
    { .name = "property_named_keys", .decls = "struct R30: Codable { var CodingKeys: Int }", .why = "has the name" },
    { .name = "no_keys_at_all", .decls = "enum R31: Decodable { case a; enum CodingKeys: CodingKey {} }", .why = "no case has a key" },
};

int main(int argc, char **argv) {
    return conf_harness_main(argc, argv, k_cases, CONF_COUNT(k_cases), k_refusals, CONF_COUNT(k_refusals));
}
