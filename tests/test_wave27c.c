/*
 * Wave-27C native arm64 Swift 6.4.4 ABI verification harness.
 * Tests:
 *   1. Generic free functions:
 *      - identity<T> (@in_guaranteed copy), identityConsuming<T> (@in take),
 *        monomorphized identity_spec (C-buffer + _swift ABI)
 *      - swapPair<A, B> (decomposed tuple-return ABI) + swapPair_spec
 *      - mapValue<T, U> (closure ctx in x20) + mapValue_spec
 *   2. Generic methods on concrete & generic types:
 *      - Box<T>.map<U> (with Box<U>.init and direct offset 0 fast path)
 *      - TaggedBox<T>.map<U> (non-zero value_field_index)
 *      - Converter.decode<T: Decodable>(_:from:) throwing via swifterror x21
 *      - makeDefault<T: Defaultable>(_: T.Type) metatype factory
 *   3. Sequence / Collection / Comparable / Hashable helpers + metatypes:
 *      - minVal, clampVal, compare3 (Comparable + Equatable base WT)
 *      - hashOf, hashPair (72B Hasher + Hashable witness dispatch)
 *      - collectionCount, collectionIsEmpty (Collection witness dispatch)
 *      - sequenceFirst, sequenceCount, sequenceContains (associated types + ARC)
 *      - metatype size / stride / align / same / reflecting name
 *   4. Generic field offset / layout helper:
 *      - cg_generic_field_offset (structs & classes, params & reqs)
 *      - cg_emit_generic_field_offset_fn vs live Swift 6.4.4 metadata
 */
#include "codegen_generics.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "CHECK FAILED line %d: %s\n", __LINE__, #expr); exit(1); \
} } while (0)

static void write_file(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    CHECK(f && fputs(text, f) >= 0 && fclose(f) == 0);
}

static void check_validation_and_layout(CgModule *mod) {
    /* Invalid args rejected cleanly before mutating module */
    CHECK(!cg_emit_generic_identity_fn(mod, NULL));
    CHECK(!cg_emit_generic_identity_spec(mod, "_bad", NULL));
    CHECK(!cg_emit_generic_box_map_fn(mod, "_bad_box", 0, 0, NULL));
    CHECK(!cg_emit_generic_box_map_fn(mod, "_bad_box2", 5, 0, NULL));
    CHECK(!cg_emit_generic_metatype_init_fn(mod, "_bad_meta", 5000));
    CHECK(!cg_emit_generic_field_offset_fn(mod, "_bad_off", CG_GEN_LAYOUT_STRUCT, 20, 0, 0));

    CgGenericFieldLayout fl;
    CHECK(!cg_generic_field_offset(CG_GEN_LAYOUT_STRUCT, 0, 0, NULL, 0, 0, NULL));
    CHECK(!cg_generic_field_offset(CG_GEN_LAYOUT_STRUCT, 20, 0, NULL, 0, 0, &fl));

    /* Metadata offset vector calculations */
    CHECK(cg_generic_field_offset(CG_GEN_LAYOUT_STRUCT, 1, 0, NULL, 0, 0, &fl));
    CHECK(fl.meta_vector_off == 24 && fl.meta_entry_bytes == 4);
    CHECK(cg_generic_field_offset(CG_GEN_LAYOUT_STRUCT, 1, 0, NULL, 0, 1, &fl));
    CHECK(fl.meta_vector_off == 28 && fl.meta_entry_bytes == 4);
    CHECK(cg_generic_field_offset(CG_GEN_LAYOUT_STRUCT, 1, 2, NULL, 0, 2, &fl));
    CHECK(fl.meta_vector_off == 48 && fl.meta_entry_bytes == 4);
    CHECK(cg_generic_field_offset(CG_GEN_LAYOUT_CLASS, 1, 0, NULL, 0, 0, &fl));
    CHECK(fl.meta_vector_off == 88 && fl.meta_entry_bytes == 8);
    CHECK(cg_generic_field_offset(CG_GEN_LAYOUT_CLASS, 2, 1, NULL, 0, 1, &fl));
    CHECK(fl.meta_vector_off == 112 && fl.meta_entry_bytes == 8);

    /* Concrete instance layout calculation: struct { Bool, Int, String, Bool } */
    CgGenType sf[4] = { cg_gty_bool(), cg_gty_int(), cg_gty_string(), cg_gty_bool() };
    CHECK(cg_generic_field_offset(CG_GEN_LAYOUT_STRUCT, 1, 0, sf, 4, 0, &fl));
    CHECK(fl.field_offset == 0 && fl.total_size == 33 && fl.total_stride == 40 && fl.total_align == 8 && fl.is_nontrivial);
    CHECK(cg_generic_field_offset(CG_GEN_LAYOUT_STRUCT, 1, 0, sf, 4, 1, &fl));
    CHECK(fl.field_offset == 8);
    CHECK(cg_generic_field_offset(CG_GEN_LAYOUT_STRUCT, 1, 0, sf, 4, 2, &fl));
    CHECK(fl.field_offset == 16);
    CHECK(cg_generic_field_offset(CG_GEN_LAYOUT_STRUCT, 1, 0, sf, 4, 3, &fl));
    CHECK(fl.field_offset == 32);

    /* Concrete class layout (16B SwiftObject header) */
    CgGenType cf[2] = { cg_gty_bool(), cg_gty_int() };
    CHECK(cg_generic_field_offset(CG_GEN_LAYOUT_CLASS, 1, 0, cf, 2, 0, &fl));
    CHECK(fl.field_offset == 16 && fl.total_size == 32 && fl.total_align == 8 && fl.is_nontrivial);
    CHECK(cg_generic_field_offset(CG_GEN_LAYOUT_CLASS, 1, 0, cf, 2, 1, &fl));
    CHECK(fl.field_offset == 24);

    CHECK(!mod->header_emitted && mod->me.secs[mod->secs.text].len == 0);
}

static void emit_module(const char *obj_path) {
    CgModule *mod = calloc(1, sizeof(*mod));
    CHECK(mod);
    cg_mod_init(mod, "W27C");
    check_validation_and_layout(mod);

    /* 1. Generic free functions (unspecialized + specialized) */
    CHECK(cg_emit_generic_identity_fn(mod, "_w27_identity"));
    CHECK(!cg_emit_generic_identity_fn(mod, "_w27_identity")); /* duplicate reject */
    CHECK(cg_emit_generic_identity_take_fn(mod, "_w27_identity_take"));
    CHECK(cg_emit_generic_swap_pair_fn(mod, "_w27_swap_pair"));
    CHECK(cg_emit_generic_map_value_fn(mod, "_w27_map_value"));

    CgGenType ty_int = cg_gty_int();
    CgGenType ty_dbl = cg_gty_double();
    CgGenType ty_bool = cg_gty_bool();
    CgGenType ty_str = cg_gty_string();
    CHECK(cg_emit_generic_identity_spec(mod, "_w27_id_int", &ty_int));
    CHECK(cg_emit_generic_identity_spec(mod, "_w27_id_dbl", &ty_dbl));
    CHECK(cg_emit_generic_identity_spec(mod, "_w27_id_bool", &ty_bool));
    CHECK(cg_emit_generic_identity_spec(mod, "_w27_id_str", &ty_str));
    CHECK(cg_emit_generic_swap_pair_spec(mod, "_w27_swap_is", &ty_int, &ty_str));
    CHECK(cg_emit_generic_map_value_spec(mod, "_w27_map_is", &ty_int, &ty_str));
    CHECK(cg_emit_generic_map_value_spec(mod, "_w27_map_si", &ty_str, &ty_int));

    /* 2. Generic methods */
    CHECK(cg_emit_generic_box_map_fn(mod, "_w27_box_map_init", 1, 0,
                                     "_$s3Lib3BoxV5valueACyxGx_tcfC"));
    CHECK(cg_emit_generic_box_map_fn(mod, "_w27_box_map_direct", 1, 0, NULL));
    CHECK(cg_emit_generic_box_map_fn(mod, "_w27_tbox_map", 1, 1,
                                     "_$s3Lib3BoxV5valueACyxGx_tcfC"));
    CHECK(cg_emit_generic_converter_decode_fn(mod, "_w27_conv_decode"));
    CHECK(cg_emit_generic_metatype_init_fn(mod, "_w27_make_default", 0));

    /* 3. Comparable / Hashable / Collection / Sequence + Metatypes */
    CHECK(cg_emit_generic_min_fn(mod, "_w27_min"));
    CHECK(cg_emit_generic_clamp_fn(mod, "_w27_clamp"));
    CHECK(cg_emit_generic_compare3_fn(mod, "_w27_compare3"));
    CHECK(cg_emit_generic_hash_value_fn(mod, "_w27_hash_val"));
    CHECK(cg_emit_generic_hash_pair_fn(mod, "_w27_hash_pair"));
    CHECK(cg_emit_generic_collection_count_fn(mod, "_w27_coll_count"));
    CHECK(cg_emit_generic_collection_is_empty_fn(mod, "_w27_coll_empty"));
    CHECK(cg_emit_generic_sequence_first_fn(mod, "_w27_seq_first"));
    CHECK(cg_emit_generic_sequence_count_fn(mod, "_w27_seq_count"));
    CHECK(cg_emit_generic_sequence_contains_fn(mod, "_w27_seq_contains"));
    CHECK(cg_emit_generic_metatype_size_fn(mod, "_w27_meta_size"));
    CHECK(cg_emit_generic_metatype_stride_fn(mod, "_w27_meta_stride"));
    CHECK(cg_emit_generic_metatype_align_fn(mod, "_w27_meta_align"));
    CHECK(cg_emit_generic_metatype_same_fn(mod, "_w27_meta_same"));
    CHECK(cg_emit_generic_metatype_name_fn(mod, "_w27_meta_name"));

    /* 4. Live metadata field offset loaders */
    CHECK(cg_emit_generic_field_offset_fn(mod, "_w27_off_struct_f1",
                                          CG_GEN_LAYOUT_STRUCT, 1, 0, 1));
    CHECK(cg_emit_generic_field_offset_fn(mod, "_w27_off_struct_f2",
                                          CG_GEN_LAYOUT_STRUCT, 1, 0, 2));
    CHECK(cg_emit_generic_field_offset_fn(mod, "_w27_off_constr_f1",
                                          CG_GEN_LAYOUT_STRUCT, 1, 1, 1));
    CHECK(cg_emit_generic_field_offset_fn(mod, "_w27_off_class_f1",
                                          CG_GEN_LAYOUT_CLASS, 1, 0, 1));
    CHECK(cg_emit_generic_field_offset_fn(mod, "_w27_off_class_f2",
                                          CG_GEN_LAYOUT_CLASS, 1, 0, 2));

    CHECK(cg_mod_write_obj(mod, obj_path, CG_PLAT_MACOS));
    cg_mod_free(mod);
    free(mod);
}

static const char lib_swift[] =
    "import Foundation\n"
    "public protocol Defaultable {\n"
    "    static func makeDefault() -> Self\n"
    "}\n"
    "public struct Box<T> {\n"
    "    public var value: T\n"
    "    public init(value: T) { self.value = value }\n"
    "}\n"
    "public struct TaggedBox<T> {\n"
    "    public var tag: Int\n"
    "    public var value: T\n"
    "    public init(tag: Int, value: T) { self.tag = tag; self.value = value }\n"
    "}\n"
    "public struct Converter {\n"
    "    public var version: Int\n"
    "    public init(version: Int) { self.version = version }\n"
    "}\n"
    "public struct LayoutRec<T> {\n"
    "    public var flag: Bool\n"
    "    public var payload: T\n"
    "    public var tail: Int\n"
    "    public init(flag: Bool, payload: T, tail: Int) {\n"
    "        self.flag = flag; self.payload = payload; self.tail = tail\n"
    "    }\n"
    "}\n"
    "public struct ConstrRec<T: Equatable> {\n"
    "    public var tag: Bool\n"
    "    public var item: T\n"
    "    public init(tag: Bool, item: T) { self.tag = tag; self.item = item }\n"
    "}\n"
    "public final class LayoutCls<T> {\n"
    "    public var head: Bool\n"
    "    public var mid: T\n"
    "    public var tail: Int\n"
    "    public init(head: Bool, mid: T, tail: Int) {\n"
    "        self.head = head; self.mid = mid; self.tail = tail\n"
    "    }\n"
    "}\n";

static const char driver_swift[] =
    "import Foundation\n"
    "import Lib\n"
    "\n"
    "@_silgen_name(\"w27_identity\") func w27Identity<T>(_ x: T) -> T\n"
    "@_silgen_name(\"w27_identity_take\") func w27IdentityTake<T>(_ x: consuming T) -> T\n"
    "@_silgen_name(\"w27_id_int_swift\") func w27IdIntSwift(_ x: Int) -> Int\n"
    "@_silgen_name(\"w27_id_dbl_swift\") func w27IdDblSwift(_ x: Double) -> Double\n"
    "@_silgen_name(\"w27_id_bool_swift\") func w27IdBoolSwift(_ x: Bool) -> Bool\n"
    "@_silgen_name(\"w27_id_str_swift\") func w27IdStrSwift(_ x: String) -> String\n"
    "@_silgen_name(\"w27_id_int\") func w27IdIntBuf(_ x: UnsafePointer<Int>, _ out: UnsafeMutablePointer<Int>)\n"
    "@_silgen_name(\"w27_id_str\") func w27IdStrBuf(_ x: UnsafePointer<String>, _ out: UnsafeMutablePointer<String>)\n"
    "@_silgen_name(\"w27_swap_pair\") func w27SwapPair<A, B>(_ a: A, _ b: B) -> (B, A)\n"
    "@_silgen_name(\"w27_swap_is\") func w27SwapISBuf(_ a: UnsafePointer<Int>, _ b: UnsafePointer<String>, _ ob: UnsafeMutablePointer<String>, _ oa: UnsafeMutablePointer<Int>)\n"
    "@_silgen_name(\"w27_map_value\") func w27MapValue<T, U>(_ x: T, _ f: (T) -> U) -> U\n"
    "@_silgen_name(\"w27_map_is\") func w27MapISBuf(_ x: UnsafePointer<Int>, _ f: @convention(c) (UnsafeMutableRawPointer, UnsafeRawPointer, UnsafeMutableRawPointer?) -> Void, _ ctx: UnsafeMutableRawPointer?, _ out: UnsafeMutablePointer<String>)\n"
    "@_silgen_name(\"w27_min\") func w27Min<T: Comparable>(_ a: T, _ b: T) -> T\n"
    "@_silgen_name(\"w27_clamp\") func w27Clamp<T: Comparable>(_ x: T, _ lo: T, _ hi: T) -> T\n"
    "@_silgen_name(\"w27_compare3\") func w27Compare3<T: Comparable>(_ a: T, _ b: T) -> Int\n"
    "@_silgen_name(\"w27_hash_val\") func w27HashVal<T: Hashable>(_ x: T) -> Int\n"
    "@_silgen_name(\"w27_hash_pair\") func w27HashPair<A: Hashable, B: Hashable>(_ a: A, _ b: B) -> Int\n"
    "@_silgen_name(\"w27_coll_count\") func w27CollCount<C: Collection>(_ c: C) -> Int\n"
    "@_silgen_name(\"w27_coll_empty\") func w27CollEmpty<C: Collection>(_ c: C) -> Bool\n"
    "@_silgen_name(\"w27_seq_first\") func w27SeqFirst<S: Sequence>(_ s: S) -> S.Element?\n"
    "@_silgen_name(\"w27_seq_count\") func w27SeqCount<S: Sequence>(_ s: S) -> Int\n"
    "@_silgen_name(\"w27_seq_contains\") func w27SeqContains<S: Sequence>(_ s: S, _ target: S.Element) -> Bool where S.Element: Equatable\n"
    "@_silgen_name(\"w27_meta_size\") func w27MetaSize<T>(_ t: T.Type) -> Int\n"
    "@_silgen_name(\"w27_meta_stride\") func w27MetaStride<T>(_ t: T.Type) -> Int\n"
    "@_silgen_name(\"w27_meta_align\") func w27MetaAlign<T>(_ t: T.Type) -> Int\n"
    "@_silgen_name(\"w27_meta_same\") func w27MetaSame<A, B>(_ a: A.Type, _ b: B.Type) -> Bool\n"
    "@_silgen_name(\"w27_meta_name\") func w27MetaName<T>(_ t: T.Type) -> String\n"
    "@_silgen_name(\"w27_make_default\") func w27MakeDefault<T: Defaultable>(_ t: T.Type) -> T\n"
    "@_silgen_name(\"w27_off_struct_f1\") func w27OffStructF1(_ meta: UnsafeRawPointer) -> Int\n"
    "@_silgen_name(\"w27_off_struct_f2\") func w27OffStructF2(_ meta: UnsafeRawPointer) -> Int\n"
    "@_silgen_name(\"w27_off_constr_f1\") func w27OffConstrF1(_ meta: UnsafeRawPointer) -> Int\n"
    "@_silgen_name(\"w27_off_class_f1\") func w27OffClassF1(_ meta: UnsafeRawPointer) -> Int\n"
    "@_silgen_name(\"w27_off_class_f2\") func w27OffClassF2(_ meta: UnsafeRawPointer) -> Int\n"
    "\n"
    "extension Box {\n"
    "    @_silgen_name(\"w27_box_map_init\")\n"
    "    func mapInit<U>(_ f: (T) -> U) -> Box<U>\n"
    "    @_silgen_name(\"w27_box_map_direct\")\n"
    "    func mapDirect<U>(_ f: (T) -> U) -> Box<U>\n"
    "}\n"
    "extension TaggedBox {\n"
    "    @_silgen_name(\"w27_tbox_map\")\n"
    "    func mapTagged<U>(_ f: (T) -> U) -> Box<U>\n"
    "}\n"
    "extension Converter {\n"
    "    @_silgen_name(\"w27_conv_decode\")\n"
    "    func decodeVia<T: Decodable>(_ t: T.Type, from decoder: any Decoder) throws -> T\n"
    "}\n"
    "\n"
    "final class Counter { var live = 0 }\n"
    "final class Token: Equatable, Hashable {\n"
    "    let counter: Counter\n"
    "    let id: Int\n"
    "    init(_ counter: Counter, _ id: Int) {\n"
    "        self.counter = counter; self.id = id; counter.live += 1\n"
    "    }\n"
    "    deinit { counter.live -= 1 }\n"
    "    static func == (l: Token, r: Token) -> Bool { l.id == r.id }\n"
    "    func hash(into hasher: inout Hasher) { hasher.combine(id) }\n"
    "}\n"
    "struct BigRec: Equatable, Hashable {\n"
    "    let a: Int; let b: Int; let label: String; let tok: Token\n"
    "}\n"
    "struct Ranked: Comparable {\n"
    "    let score: Int\n"
    "    let counter: Counter\n"
    "    static func == (l: Ranked, r: Ranked) -> Bool {\n"
    "        l.counter.live += 1; return l.score == r.score\n"
    "    }\n"
    "    static func < (l: Ranked, r: Ranked) -> Bool {\n"
    "        l.counter.live += 10; return l.score < r.score\n"
    "    }\n"
    "}\n"
    "struct TokenSeq: Sequence {\n"
    "    let tokens: [Token]\n"
    "    struct Iter: IteratorProtocol {\n"
    "        let tokens: [Token]\n"
    "        var idx = 0\n"
    "        mutating func next() -> Token? {\n"
    "            guard idx < tokens.count else { return nil }\n"
    "            let t = tokens[idx]; idx += 1; return t\n"
    "        }\n"
    "    }\n"
    "    func makeIterator() -> Iter { Iter(tokens: tokens) }\n"
    "}\n"
    "struct SamplePayload: Codable, Equatable {\n"
    "    let name: String\n"
    "    let count: Int\n"
    "    let scores: [Int]\n"
    "}\n"
    "struct DefItem: Defaultable, Equatable {\n"
    "    let label: String\n"
    "    let num: Int\n"
    "    static func makeDefault() -> DefItem { DefItem(label: \"default-value-long-heap-string-123456\", num: 42) }\n"
    "}\n"
    "struct FakeErr: Error {}\n"
    "struct StubSingleValueDecoder: Decoder {\n"
    "    var codingPath: [CodingKey] { [] }\n"
    "    var userInfo: [CodingUserInfoKey: Any] { [:] }\n"
    "    let value: SamplePayload?\n"
    "    func container<Key: CodingKey>(keyedBy type: Key.Type) throws -> KeyedDecodingContainer<Key> { throw FakeErr() }\n"
    "    func unkeyedContainer() throws -> UnkeyedDecodingContainer { throw FakeErr() }\n"
    "    func singleValueContainer() throws -> SingleValueDecodingContainer {\n"
    "        guard let v = value else { throw FakeErr() }\n"
    "        return StubSVC(value: v)\n"
    "    }\n"
    "}\n"
    "struct StubSVC: SingleValueDecodingContainer {\n"
    "    var codingPath: [CodingKey] { [] }\n"
    "    let value: SamplePayload\n"
    "    func decodeNil() -> Bool { false }\n"
    "    func decode(_ type: Bool.Type) throws -> Bool { throw FakeErr() }\n"
    "    func decode(_ type: String.Type) throws -> String { throw FakeErr() }\n"
    "    func decode(_ type: Double.Type) throws -> Double { throw FakeErr() }\n"
    "    func decode(_ type: Float.Type) throws -> Float { throw FakeErr() }\n"
    "    func decode(_ type: Int.Type) throws -> Int { throw FakeErr() }\n"
    "    func decode(_ type: Int8.Type) throws -> Int8 { throw FakeErr() }\n"
    "    func decode(_ type: Int16.Type) throws -> Int16 { throw FakeErr() }\n"
    "    func decode(_ type: Int32.Type) throws -> Int32 { throw FakeErr() }\n"
    "    func decode(_ type: Int64.Type) throws -> Int64 { throw FakeErr() }\n"
    "    func decode(_ type: UInt.Type) throws -> UInt { throw FakeErr() }\n"
    "    func decode(_ type: UInt8.Type) throws -> UInt8 { throw FakeErr() }\n"
    "    func decode(_ type: UInt16.Type) throws -> UInt16 { throw FakeErr() }\n"
    "    func decode(_ type: UInt32.Type) throws -> UInt32 { throw FakeErr() }\n"
    "    func decode(_ type: UInt64.Type) throws -> UInt64 { throw FakeErr() }\n"
    "    func decode<T: Decodable>(_ type: T.Type) throws -> T {\n"
    "        if let r = value as? T { return r }\n"
    "        throw FakeErr()\n"
    "    }\n"
    "}\n"
    "struct BoxedDecoder: Decoder {\n"
    "    let a: Int; let b: Int; let c: Int; let d: Int; let payload: SamplePayload\n"
    "    var codingPath: [CodingKey] { [] }\n"
    "    var userInfo: [CodingUserInfoKey: Any] { [:] }\n"
    "    func container<Key: CodingKey>(keyedBy type: Key.Type) throws -> KeyedDecodingContainer<Key> { throw FakeErr() }\n"
    "    func unkeyedContainer() throws -> UnkeyedDecodingContainer { throw FakeErr() }\n"
    "    func singleValueContainer() throws -> SingleValueDecodingContainer { StubSVC(value: payload) }\n"
    "}\n"
    "struct SampleBoxDec: Decodable, Equatable {\n"
    "    let p: SamplePayload\n"
    "    init(from decoder: any Decoder) throws {\n"
    "        let c = try decoder.singleValueContainer()\n"
    "        self.p = try c.decode(SamplePayload.self)\n"
    "    }\n"
    "}\n"
    "\n"
    "func metaPtr<T>(_ t: T.Type) -> UnsafeRawPointer {\n"
    "    unsafeBitCast(t, to: UnsafeRawPointer.self)\n"
    "}\n"
    "\n"
    "@inline(never) func testFreeFunctions(_ c: Counter, _ text: String) {\n"
    "    precondition(w27Identity(42) == 42)\n"
    "    precondition(w27Identity(3.5 as Double) == 3.5)\n"
    "    precondition(w27Identity(true) == true)\n"
    "    precondition(w27Identity(text) == text)\n"
    "    precondition(w27IdIntSwift(99) == 99)\n"
    "    precondition(w27IdDblSwift(2.25) == 2.25)\n"
    "    precondition(w27IdBoolSwift(true) == true && w27IdBoolSwift(false) == false)\n"
    "    precondition(w27IdStrSwift(text) == text)\n"
    "    do {\n"
    "        var xi = 123, oi = 0\n"
    "        w27IdIntBuf(&xi, &oi); precondition(oi == 123)\n"
    "        var xs = text\n"
    "        let os = UnsafeMutablePointer<String>.allocate(capacity: 1)\n"
    "        w27IdStrBuf(&xs, os)\n"
    "        precondition(os.pointee == text)\n"
    "        os.deinitialize(count: 1); os.deallocate()\n"
    "        let ob = UnsafeMutablePointer<String>.allocate(capacity: 1)\n"
    "        var oi2 = 0\n"
    "        w27SwapISBuf(&xi, &xs, ob, &oi2)\n"
    "        precondition(ob.pointee == text && oi2 == 123)\n"
    "        ob.deinitialize(count: 1); ob.deallocate()\n"
    "        var xk = 42, ok = 0\n"
    "        let cb: @convention(c) (UnsafeMutableRawPointer, UnsafeRawPointer, UnsafeMutableRawPointer?) -> Void = { outP, inP, ctxP in\n"
    "            let v = inP.load(as: Int.self)\n"
    "            let bias = ctxP!.load(as: Int.self)\n"
    "            outP.initializeMemory(as: String.self, repeating: \"c=\\(v + bias)-long-heap-string-xyz\", count: 1)\n"
    "        }\n"
    "        var bias = 58\n"
    "        let om = UnsafeMutablePointer<String>.allocate(capacity: 1)\n"
    "        w27MapISBuf(&xk, cb, &bias, om)\n"
    "        precondition(om.pointee == \"c=100-long-heap-string-xyz\")\n"
    "        om.deinitialize(count: 1); om.deallocate()\n"
    "        ok = 0; _ = ok\n"
    "    }\n"
    "    do {\n"
    "        let t = Token(c, 7)\n"
    "        let big = BigRec(a: 11, b: 22, label: text, tok: t)\n"
    "        let big2 = w27Identity(big)\n"
    "        withExtendedLifetime(big2) { precondition(big2 == big && c.live == 1) }\n"
    "        let big3 = w27IdentityTake(big2)\n"
    "        withExtendedLifetime(big3) { precondition(big3 == big && c.live == 1) }\n"
    "        let (rs, ri) = w27SwapPair(77, text)\n"
    "        precondition(rs == text && ri == 77)\n"
    "        let (bOut, tOut) = w27SwapPair(Token(c, 9), big3)\n"
    "        withExtendedLifetime((bOut, tOut)) {\n"
    "            precondition(bOut == big && tOut.id == 9 && c.live == 2)\n"
    "        }\n"
    "    }\n"
    "    precondition(c.live == 0)\n"
    "    do {\n"
    "        let bias = 100\n"
    "        let r1 = w27MapValue(7) { \"v=\\($0 + bias)-\" + text }\n"
    "        precondition(r1 == \"v=107-\" + text)\n"
    "        let r2 = w27MapValue(BigRec(a: 3, b: 4, label: text, tok: Token(c, 5))) { $0.a + $0.b + $0.tok.id }\n"
    "        precondition(r2 == 12)\n"
    "    }\n"
    "    precondition(c.live == 0)\n"
    "}\n"
    "\n"
    "@inline(never) func testGenericMethods(_ c: Counter, _ text: String) {\n"
    "    let mul = 3\n"
    "    do {\n"
    "        let b1 = Box(value: 10)\n"
    "        let b2 = b1.mapInit { $0 * mul }\n"
    "        precondition(b2.value == 30)\n"
    "        let b3 = b1.mapDirect { \"s=\\($0)-\" + text }\n"
    "        precondition(b3.value == \"s=10-\" + text)\n"
    "        let bt = Box(value: Token(c, 15))\n"
    "        let bBig = bt.mapInit { BigRec(a: $0.id, b: $0.id * 2, label: text, tok: $0) }\n"
    "        precondition(bBig.value.a == 15 && bBig.value.b == 30 && bBig.value.label == text)\n"
    "        let tb = TaggedBox(tag: 99, value: text)\n"
    "        let tbOut = tb.mapTagged { $0.count }\n"
    "        precondition(tbOut.value == text.count)\n"
    "    }\n"
    "    precondition(c.live == 0)\n"
    "    do {\n"
    "        let conv = Converter(version: 1)\n"
    "        let want = SamplePayload(name: text, count: 5, scores: [1, 2, 3])\n"
    "        let decInline = StubSingleValueDecoder(value: want)\n"
    "        let got1 = try! conv.decodeVia(SampleBoxDec.self, from: decInline)\n"
    "        precondition(got1.p == want)\n"
    "        let decBoxed = BoxedDecoder(a: 1, b: 2, c: 3, d: 4, payload: want)\n"
    "        let got2 = try! conv.decodeVia(SampleBoxDec.self, from: decBoxed)\n"
    "        precondition(got2.p == want)\n"
    "        var threw = false\n"
    "        do {\n"
    "            _ = try conv.decodeVia(SampleBoxDec.self, from: StubSingleValueDecoder(value: nil))\n"
    "        } catch is FakeErr { threw = true } catch { preconditionFailure() }\n"
    "        precondition(threw)\n"
    "        let def = w27MakeDefault(DefItem.self)\n"
    "        precondition(def == DefItem.makeDefault())\n"
    "    }\n"
    "}\n"
    "\n"
    "@inline(never) func testConstrainedAndMetatypes(_ c: Counter, _ text: String) {\n"
    "    precondition(w27Min(3, 9) == 3 && w27Min(9, 3) == 3)\n"
    "    precondition(w27Min(text, text + \"z\") == text)\n"
    "    precondition(w27Clamp(5, 1, 10) == 5 && w27Clamp(-2, 1, 10) == 1 && w27Clamp(99, 1, 10) == 10)\n"
    "    precondition(w27Compare3(2, 5) == -1 && w27Compare3(5, 5) == 0 && w27Compare3(9, 5) == 1)\n"
    "    let rc = Counter()\n"
    "    let r1 = Ranked(score: 4, counter: rc), r2 = Ranked(score: 8, counter: rc)\n"
    "    precondition(w27Compare3(r1, r2) == -1 && rc.live == 10)\n"
    "    precondition(w27Compare3(r2, r2) == 0 && rc.live == 21)\n"
    "    precondition(w27Compare3(r2, r1) == 1 && rc.live == 32)\n"
    "\n"
    "    var h1 = Hasher(); h1.combine(text); let wantH1 = h1.finalize()\n"
    "    precondition(w27HashVal(text) == wantH1)\n"
    "    var h2 = Hasher(); h2.combine(42); h2.combine(text); let wantH2 = h2.finalize()\n"
    "    precondition(w27HashPair(42, text) == wantH2)\n"
    "\n"
    "    let arr = [text, text + \"1\", text + \"2\"]\n"
    "    precondition(w27CollCount(arr) == 3 && !w27CollEmpty(arr))\n"
    "    precondition(w27CollCount([] as [String]) == 0 && w27CollEmpty([] as [String]))\n"
    "    let st: Set<Int> = [10, 20]\n"
    "    precondition(w27CollCount(st) == 2 && !w27CollEmpty(st))\n"
    "    precondition(w27SeqFirst(arr) == text)\n"
    "    precondition(w27SeqFirst([] as [String]) == nil)\n"
    "    precondition(w27SeqCount(arr) == 3 && w27SeqCount([] as [String]) == 0)\n"
    "    precondition(w27SeqCount(1...7) == 7)\n"
    "    precondition(w27SeqContains(arr, text + \"1\") && !w27SeqContains(arr, \"missing\"))\n"
    "    do {\n"
    "        let tseq = TokenSeq(tokens: [Token(c, 1), Token(c, 2), Token(c, 3)])\n"
    "        precondition(w27SeqFirst(tseq)?.id == 1)\n"
    "        precondition(w27SeqCount(tseq) == 3)\n"
    "        precondition(w27SeqContains(tseq, Token(c, 2)))\n"
    "        precondition(!w27SeqContains(tseq, Token(c, 99)))\n"
    "    }\n"
    "    precondition(c.live == 0)\n"
    "\n"
    "    precondition(w27MetaSize(Int.self) == MemoryLayout<Int>.size)\n"
    "    precondition(w27MetaSize(BigRec.self) == MemoryLayout<BigRec>.size)\n"
    "    precondition(w27MetaStride(Bool.self) == MemoryLayout<Bool>.stride)\n"
    "    precondition(w27MetaStride(BigRec.self) == MemoryLayout<BigRec>.stride)\n"
    "    precondition(w27MetaAlign(String.self) == MemoryLayout<String>.alignment)\n"
    "    precondition(w27MetaAlign(BigRec.self) == MemoryLayout<BigRec>.alignment)\n"
    "    precondition(w27MetaSame(Int.self, Int.self))\n"
    "    precondition(!w27MetaSame(Int.self, String.self))\n"
    "    precondition(w27MetaName(Box<String>.self) == String(reflecting: Box<String>.self))\n"
    "    precondition(w27MetaName(BigRec.self) == String(reflecting: BigRec.self))\n"
    "}\n"
    "\n"
    "@inline(never) func testFieldOffsets() {\n"
    "    precondition(w27OffStructF1(metaPtr(LayoutRec<Int>.self)) == MemoryLayout<LayoutRec<Int>>.offset(of: \\.payload)!)\n"
    "    precondition(w27OffStructF2(metaPtr(LayoutRec<Int>.self)) == MemoryLayout<LayoutRec<Int>>.offset(of: \\.tail)!)\n"
    "    precondition(w27OffStructF1(metaPtr(LayoutRec<String>.self)) == MemoryLayout<LayoutRec<String>>.offset(of: \\.payload)!)\n"
    "    precondition(w27OffStructF2(metaPtr(LayoutRec<String>.self)) == MemoryLayout<LayoutRec<String>>.offset(of: \\.tail)!)\n"
    "    precondition(w27OffStructF1(metaPtr(LayoutRec<BigRec>.self)) == MemoryLayout<LayoutRec<BigRec>>.offset(of: \\.payload)!)\n"
    "    precondition(w27OffStructF2(metaPtr(LayoutRec<BigRec>.self)) == MemoryLayout<LayoutRec<BigRec>>.offset(of: \\.tail)!)\n"
    "    precondition(w27OffConstrF1(metaPtr(ConstrRec<Int>.self)) == MemoryLayout<ConstrRec<Int>>.offset(of: \\.item)!)\n"
    "    precondition(w27OffConstrF1(metaPtr(ConstrRec<String>.self)) == MemoryLayout<ConstrRec<String>>.offset(of: \\.item)!)\n"
    "    precondition(w27OffClassF1(metaPtr(LayoutCls<Int>.self)) == 24)\n"
    "    precondition(w27OffClassF2(metaPtr(LayoutCls<Int>.self)) == 32)\n"
    "    precondition(w27OffClassF1(metaPtr(LayoutCls<String>.self)) == 24)\n"
    "    precondition(w27OffClassF2(metaPtr(LayoutCls<String>.self)) == 40)\n"
    "    precondition(w27OffClassF1(metaPtr(LayoutCls<Bool>.self)) == 17)\n"
    "    precondition(w27OffClassF2(metaPtr(LayoutCls<Bool>.self)) == 24)\n"
    "}\n"
    "\n"
    "@main struct Run {\n"
    "    static func main() {\n"
    "        let c = Counter()\n"
    "        for i in 0..<50 {\n"
    "            let text = String(repeating: \"x\\(i)\", count: 32)\n"
    "            testFreeFunctions(c, text)\n"
    "            precondition(c.live == 0)\n"
    "            testGenericMethods(c, text)\n"
    "            precondition(c.live == 0)\n"
    "            testConstrainedAndMetatypes(c, text)\n"
    "            precondition(c.live == 0)\n"
    "            testFieldOffsets()\n"
    "        }\n"
    "        print(\"WAVE27C_OK\")\n"
    "    }\n"
    "}\n";

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    emit_module("Generated27C.o");
    write_file("Lib.swift", lib_swift);
    write_file("Driver.swift", driver_swift);
    printf("EMIT27C_OK\n");
    return 0;
}
