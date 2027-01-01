#include "../compiler/runtime_cast_emit.h"
#include <assert.h>
#include <unistd.h>

/* Cast tests. */
static const char cast_declarations[] =
    "@_silgen_name(\"rc_cast_conditional\") func maybe<S,D>(_ s: S,_ t: D.Type) -> D?\n"
    "@_silgen_name(\"rc_cast_force\") func force<S,D>(_ s: S,_ t: D.Type) -> D\n"
    "@_silgen_name(\"rc_cast_is\") func accepts<S,D>(_ s: S,_ t: D.Type) -> Bool\n"
    "@_silgen_name(\"rc_cast_take_conditional\") func takeMaybe<S,D>(_ s: consuming S,_ t: D.Type) -> D?\n"
    "@_silgen_name(\"rc_cast_take_force\") func takeForce<S,D>(_ s: consuming S,_ t: D.Type) -> D\n"
    "@_silgen_name(\"rc_cast_any\") func maybeAny<D>(_ s: Any,_ t: D.Type) -> D?\n"
    "@_silgen_name(\"rc_cast_any_force\") func forceAny<D>(_ s: Any,_ t: D.Type) -> D\n"
    "@_silgen_name(\"rc_is_any\") func acceptsAny<D>(_ s: Any,_ t: D.Type) -> Bool\n"
    "@_silgen_name(\"rc_cast_object\") func maybeObject<D>(_ s: AnyObject,_ t: D.Type) -> D?\n"
    "@_silgen_name(\"rc_cast_error\") func maybeError<D>(_ s: any Error,_ t: D.Type) -> D?\n"
    "@_silgen_name(\"rc_cast_class\") func tryObj<D:AnyObject>(_ obj:AnyObject,_ type:D.Type) -> D?\n"
    "@_silgen_name(\"rc_cast_class_force\") func forceObj<D:AnyObject>(_ obj:AnyObject,_ type:D.Type) -> D\n"
    "@_silgen_name(\"rc_is_class\") func isObj<D:AnyObject>(_ obj:AnyObject,_ type:D.Type) -> Bool\n"
    "@_silgen_name(\"rc_cast_metatype\") func tryMeta<D>(_ metatype:Any.Type,_ type:D.Type) -> D.Type?\n"
    "@_silgen_name(\"rc_cast_metatype_force\") func forceMeta<D>(_ metatype:Any.Type,_ type:D.Type) -> D.Type\n"
    "@_silgen_name(\"rc_is_metatype\") func isMeta<D>(_ metatype:Any.Type,_ type:D.Type) -> Bool\n";

static const char cast_types[] =
    "private protocol CastPayload { var number: Int { get } }\n"
    "private protocol CastText { var text: String { get } }\n"
    "private class CastBase: CastPayload {\n"
    "    let number: Int\n"
    "    init(_ n: Int) { number = n }\n"
    "}\n"
    "private final class CastChild: CastBase, CastText {\n"
    "    var text: String { \"payload\" }\n"
    "}\n"
    "private struct CastFailure: Error, Equatable { let reason: String }\n"
    "private struct CastRecord: CastPayload, CastText, Equatable {\n"
    "    let number: Int\n"
    "    let text: String\n"
    "    let items: [Int]\n"
    "}\n"
    "private struct CastWide: CastPayload {\n"
    "    let number: Int\n"
    "    let data: (SIMD64<Int32>, SIMD32<Float>)\n"
    "    let child: CastChild\n"
    "}\n"
    "private final class CastCounter { var destroyed = 0 }\n"
    "private final class CastRef {\n"
    "    let counter: CastCounter\n"
    "    init(_ counter: CastCounter) { self.counter = counter }\n"
    "    deinit { counter.destroyed += 1 }\n"
    "}\n"
    "\n"
    "@inline(never)\n"
    "private func compareCast<S,D: Equatable>(_ s: S, _ t: D.Type) {\n"
    "    let expected = s as? D\n"
    "    let a: Any = s\n"
    "    precondition(accepts(s, t) == (s is D))\n"
    "    precondition(acceptsAny(a, t) == (a is D))\n"
    "    precondition(maybe(s, t) == expected && takeMaybe(s, t) == expected)\n"
    "    precondition(maybeAny(a, t) == (a as? D))\n"
    "    if let target = expected {\n"
    "        precondition(force(s, t) == target && takeForce(s, t) == target)\n"
    "    }\n"
    "    if let target = a as? D { precondition(forceAny(a, t) == target) }\n"
    "}\n"
    "\n"
    "private func testClassCasts() {\n"
    "    let child = CastChild(123)\n"
    "    let base = CastBase(456)\n"
    "    let obj: AnyObject = child\n"
    "    precondition(isObj(obj, CastBase.self) && isObj(obj, CastChild.self))\n"
    "    precondition(tryObj(obj, CastBase.self) === child && forceObj(obj, CastChild.self) === child)\n"
    "    precondition(tryObj(base, CastChild.self) == nil && !isObj(base, CastChild.self))\n"
    "    precondition(tryObj(\"test\" as NSString, NSString.self) == \"test\")\n"
    "    precondition(!isObj(NSNumber(value: 9), NSString.self))\n"
    "    let dynamic: Any.Type = CastChild.self\n"
    "    precondition(tryMeta(dynamic, CastBase.self) == CastChild.self)\n"
    "    precondition(forceMeta(dynamic, CastBase.self) == CastChild.self)\n"
    "    precondition(isMeta(dynamic, CastBase.self) && !isMeta(CastBase.self, CastChild.self))\n"
    "    precondition(tryMeta(dynamic, Int.self) == nil)\n"
    "    precondition(tryMeta(Int.self, Int.self) == Int.self && isMeta(String.self, String.self))\n"
    "    precondition(forceMeta(CastWide.self, CastWide.self) == CastWide.self)\n"
    "}\n";

static const char cast_tests[] =
    "@inline(never)\n"
    "private func castLifetime(_ c: CastCounter) {\n"
    "    let source: Any = CastRef(c)\n"
    "    precondition(acceptsAny(source, CastRef.self))\n"
    "    precondition(!acceptsAny(source, CastRecord.self))\n"
    "    precondition(maybeAny(source, CastRef.self) === forceAny(source, CastRef.self))\n"
    "    precondition(takeMaybe(CastRef(c), String.self) == nil)\n"
    "    precondition(takeForce(CastRef(c) as Any, CastRef.self).counter === c)\n"
    "    let kept = takeMaybe(CastRef(c), CastRef.self)\n"
    "    precondition(kept?.counter === c)\n"
    "    precondition(force(source, CastRef.self).counter === c)\n"
    "}\n"
    "\n"
    "func testCast() {\n"
    "    testClassCasts()\n"
    "    for i in [Int.min, -1, 0, 1, Int.max] {\n"
    "        compareCast(i, Int.self)\n"
    "        compareCast(i, Double.self)\n"
    "        compareCast(i, Int?.self)\n"
    "        compareCast(i, String.self)\n"
    "        compareCast(NSNumber(value: i), Int.self)\n"
    "        compareCast(AnyHashable(i), Int.self)\n"
    "    }\n"
    "    let word = String(repeating: \"e\\u{301}\\0☀️\", count: 31)\n"
    "    compareCast(word, String.self)\n"
    "    compareCast(word, NSString.self)\n"
    "    compareCast(word as NSString, String.self)\n"
    "    compareCast([word, \"x\"] as NSArray, [String].self)\n"
    "    compareCast([\"key\": 123] as NSDictionary, [String: Int].self)\n"
    "    compareCast(Optional<Int>.none, Int.self)\n"
    "    compareCast(Optional<Int>.none, Int?.self)\n"
    "    compareCast(Optional<Int>.none, String?.self)\n"
    "    compareCast(Optional<Int?>.some(nil), Int??.self)\n"
    "    compareCast(Optional<Int?>.some(13), Int.self)\n"
    "    let object: AnyObject = word as NSString\n"
    "    precondition(maybeObject(object, String.self) == word)\n"
    "    precondition(maybeObject(object, Int.self) == nil)\n"
    "    let error = CastFailure(reason: word)\n"
    "    precondition(maybeError(error, CastFailure.self) == error)\n"
    "    precondition(maybeError(error, CastRecord.self) == nil)\n"
    "    let ns = NSError(domain: word, code: 231)\n"
    "    precondition(maybeError(ns, NSError.self) === ns)\n"
    "    precondition(maybeError(ns, (any Error).self) as NSError? === ns)\n"
    "    let child = CastChild(91)\n"
    "    let parent: CastBase = child\n"
    "    precondition(force(parent, CastChild.self) === child)\n"
    "    precondition(maybeObject(parent, CastChild.self) === child)\n"
    "    precondition(!accepts(CastBase(5), CastChild.self))\n"
    "    let record = CastRecord(number: 17, text: word, items: [1, 2, 3])\n"
    "    let p: any CastPayload = record\n"
    "    let both = force(p, (any CastPayload & CastText).self)\n"
    "    precondition(both.number == 17 && both.text == word)\n"
    "    precondition(maybe(both, CastRecord.self) == record)\n"
    "    compareCast(p, CastRecord.self)\n"
    "    let wide: Any = CastWide(number: 5, data: (.init(repeating: 7), .init(repeating: 9)), child: child)\n"
    "    precondition(accepts(wide, CastWide.self) && acceptsAny(wide, CastWide.self))\n"
    "    precondition(!acceptsAny(p, CastWide.self))\n"
    "    precondition(forceAny(wide, CastWide.self).child === child)\n"
    "    precondition(maybeAny(wide, (any CastPayload).self)?.number == 5)\n"
    "    precondition(acceptsAny((), Void.self))\n"
    "    let counter = CastCounter()\n"
    "    for i in 1...64 {\n"
    "        castLifetime(counter)\n"
    "        precondition(counter.destroyed == 4 * i)\n"
    "    }\n"
    "}\n";

/* Hash tests. */
static const char hash_tests[] =
    "@_silgen_name(\"rc_anyhash_box\") func boxHash<T: Hashable>(_ x: T) -> AnyHashable\n"
    "@_silgen_name(\"rc_anyhash_base\") func unboxHash(_ x: AnyHashable) -> Any\n"
    "@_silgen_name(\"rc_anyhash_equal\") func equalHash(_ x: AnyHashable, _ y: AnyHashable) -> Bool\n"
    "@_silgen_name(\"rc_anyhash_hash\") func getHash(_ x: AnyHashable) -> Int\n"
    "@_silgen_name(\"rc_anyhash_hash_into\") func putHash(_ x: AnyHashable, _ h: inout Hasher)\n"
    "@_silgen_name(\"rc_hasher_init\") func startHash() -> Hasher\n"
    "@_silgen_name(\"rc_hasher_combine\") func mixHash<T: Hashable>(_ h: inout Hasher, _ x: T)\n"
    "@_silgen_name(\"rc_hasher_combine_bytes\") func mixBytes(_ h: inout Hasher, _ b: UnsafeRawBufferPointer)\n"
    "@_silgen_name(\"rc_hasher_finalize\") func finishHash(_ h: Hasher) -> Int\n"
    "@_silgen_name(\"rc_hash_value\") func hashValueOf<T: Hashable>(_ x: T) -> Int\n"
    "\n"
    "private final class HashToken: Hashable {\n"
    "    static func == (a: HashToken, b: HashToken) -> Bool { a === b }\n"
    "    func hash(into h: inout Hasher) { h.combine(ObjectIdentifier(self)) }\n"
    "}\n"
    "private struct LargeHash: Hashable {\n"
    "    let token: HashToken\n"
    "    let title: String\n"
    "    let words: [UInt64]\n"
    "    let payload: SIMD32<UInt64>\n"
    "}\n"
    "private enum EmptyHash: Hashable { case only }\n"
    "\n"
    "func testHash() {\n"
    "    func verify<T: Hashable>(_ x: T) {\n"
    "        let box = boxHash(x), native = AnyHashable(x)\n"
    "        precondition(equalHash(box, native))\n"
    "        precondition(getHash(box) == native.hashValue)\n"
    "        precondition(hashValueOf(x) == x.hashValue)\n"
    "        var a = startHash(), b = Hasher()\n"
    "        mixHash(&a, x)\n"
    "        b.combine(x)\n"
    "        precondition(finishHash(a) == b.finalize())\n"
    "        putHash(box, &a)\n"
    "        native.hash(into: &b)\n"
    "        precondition(finishHash(a) == b.finalize())\n"
    "    }\n"
    "    verify(EmptyHash.only)\n"
    "    verify(Optional<String>.none)\n"
    "    verify(UInt64.max)\n"
    "    verify(String(repeating: \"name\", count: 128))\n"
    "    verify(AnyHashable(-17))\n"
    "    precondition(equalHash(boxHash(32), boxHash(UInt8(32))))\n"
    "    precondition(equalHash(boxHash(-0.0), boxHash(0)))\n"
    "    precondition(!equalHash(boxHash(-1), boxHash(UInt.max)))\n"
    "    precondition(!equalHash(boxHash(Double.nan), boxHash(Double.nan)))\n"
    "    precondition(unboxHash(boxHash(123)) as? Int == 123)\n"
    "    weak var observed: HashToken?\n"
    "    do {\n"
    "        let t = HashToken()\n"
    "        observed = t\n"
    "        let x = LargeHash(token: t, title: String(repeating: \"abc\", count: 100),\n"
    "                          words: [1, 3, 5], payload: .init(repeating: 19))\n"
    "        verify(t)\n"
    "        verify(x)\n"
    "        let box = boxHash(x)\n"
    "        precondition((unboxHash(box) as? LargeHash) == x)\n"
    "        precondition(unboxHash(boxHash(t)) as? HashToken === t)\n"
    "    }\n"
    "    precondition(observed == nil)\n"
    "    let data = Array(UInt8.min...UInt8.max)\n"
    "    data.withUnsafeBytes { raw in\n"
    "        var a = startHash(), b = Hasher()\n"
    "        mixBytes(&a, UnsafeRawBufferPointer(start: nil, count: 0))\n"
    "        precondition(finishHash(a) == b.finalize())\n"
    "        for n in 0..<raw.count {\n"
    "            let input = UnsafeRawBufferPointer(rebasing: raw[1..<(1 + n)])\n"
    "            mixBytes(&a, input)\n"
    "            b.combine(bytes: input)\n"
    "            precondition(finishHash(a) == b.finalize())\n"
    "        }\n"
    "    }\n"
    "}\n";

/* Reflection tests. */

static const char reflection_tests[] =
    "@_silgen_name(\"rc_object_id\") func rcObjectID(_ x: AnyObject) -> ObjectIdentifier\n"
    "@_silgen_name(\"rc_type_id\") func rcTypeID(_ x: Any.Type) -> ObjectIdentifier\n"
    "@_silgen_name(\"rc_size\") func rcSize<T>(_ t: T.Type) -> Int\n"
    "@_silgen_name(\"rc_stride\") func rcStride<T>(_ t: T.Type) -> Int\n"
    "@_silgen_name(\"rc_alignment\") func rcAlignment<T>(_ t: T.Type) -> Int\n"
    "@_silgen_name(\"rc_type_of\") func rcTypeOf<T>(_ x: T) -> T.Type\n"
    "@_silgen_name(\"rc_dynamic_type\") func rcDynamicType(_ x: Any) -> Any.Type\n"
    "@_silgen_name(\"rc_describe\") func rcDescribe<T>(_ x: T) -> String\n"
    "@_silgen_name(\"rc_reflect\") func rcReflect<T>(_ x: T) -> String\n"
    "@_silgen_name(\"rc_equal\") func rcEqual<T: Equatable>(_ x: T, _ y: T) -> Bool\n"
    "@_silgen_name(\"rc_not_equal\") func rcNotEqual<T: Equatable>(_ x: T, _ y: T) -> Bool\n"
    "@_silgen_name(\"rc_less\") func rcLess<T: Comparable>(_ x: T, _ y: T) -> Bool\n"
    "@_silgen_name(\"rc_less_equal\") func rcLessEqual<T: Comparable>(_ x: T, _ y: T) -> Bool\n"
    "@_silgen_name(\"rc_greater\") func rcGreater<T: Comparable>(_ x: T, _ y: T) -> Bool\n"
    "@_silgen_name(\"rc_greater_equal\") func rcGreaterEqual<T: Comparable>(_ x: T, _ y: T) -> Bool\n"
    "\n"
    "private class ReflectionBase {}\n"
    "private final class ReflectionChild: ReflectionBase, CustomStringConvertible, CustomDebugStringConvertible {\n"
    "    var description: String { String(repeating: \"long text \", count: 16) }\n"
    "    var debugDescription: String { \"debug \" + description }\n"
    "}\n"
    "\n"
    "private final class ReflectionLog { var calls = \"\" }\n"
    "private struct ReflectionKey: Comparable {\n"
    "    let value: Int\n"
    "    let log: ReflectionLog\n"
    "    static func == (x: Self, y: Self) -> Bool { x.log.calls += \"=\"; return x.value == y.value }\n"
    "    static func < (x: Self, y: Self) -> Bool { x.log.calls += \"l\"; return x.value > y.value }\n"
    "    static func <= (x: Self, y: Self) -> Bool { x.log.calls += \"L\"; return x.value >= y.value }\n"
    "    static func > (x: Self, y: Self) -> Bool { x.log.calls += \"g\"; return x.value < y.value }\n"
    "    static func >= (x: Self, y: Self) -> Bool { x.log.calls += \"G\"; return x.value <= y.value }\n"
    "}\n";

static const char reflection_checks[] =
    "\n"
    "@inline(never) private func checkReflection<T>(_ x: T) {\n"
    "    precondition(rcSize(T.self) == MemoryLayout<T>.size)\n"
    "    precondition(rcStride(T.self) == MemoryLayout<T>.stride)\n"
    "    precondition(rcAlignment(T.self) == MemoryLayout<T>.alignment)\n"
    "    precondition(rcTypeID(T.self) == ObjectIdentifier(T.self))\n"
    "    precondition(rcTypeOf(x) == type(of: x))\n"
    "    let erased: Any = x\n"
    "    precondition(rcDynamicType(erased) == type(of: erased))\n"
    "    precondition(rcDescribe(x) == String(describing: x))\n"
    "    precondition(rcReflect(x) == String(reflecting: x))\n"
    "}\n"
    "\n"
    "private func checkOrdering<T: Comparable>(_ x: T, _ y: T) {\n"
    "    precondition(rcEqual(x, y) == (x == y))\n"
    "    precondition(rcNotEqual(x, y) == (x != y))\n"
    "    precondition(rcLess(x, y) == (x < y))\n"
    "    precondition(rcLessEqual(x, y) == (x <= y))\n"
    "    precondition(rcGreater(x, y) == (x > y))\n"
    "    precondition(rcGreaterEqual(x, y) == (x >= y))\n"
    "}\n"
    "\n"
    "func testReflection() {\n"
    "    let text = String(repeating: \"λ🚀\\n\", count: 64)\n"
    "    weak var survivor: ReflectionBase?\n"
    "    do {\n"
    "        let a: ReflectionBase = ReflectionChild()\n"
    "        let b = ReflectionChild()\n"
    "        survivor = a\n"
    "        precondition(rcObjectID(a) == ObjectIdentifier(a))\n"
    "        precondition(rcObjectID(a) != rcObjectID(b))\n"
    "        precondition(rcTypeOf(a) == ReflectionChild.self)\n"
    "        precondition(rcDynamicType(a) == ReflectionChild.self)\n"
    "        checkReflection(a)\n"
    "        checkReflection((a, text, b, text, 42))\n"
    "    }\n"
    "    precondition(survivor == nil)\n"
    "    checkReflection(())\n"
    "    checkReflection((UInt64.max, true))\n"
    "    checkReflection(SIMD16<UInt32>(repeating: 17))\n"
    "    checkReflection(Optional<Int>.none)\n"
    "    checkReflection([text, text])\n"
    "    checkReflection(text as Any)\n"
    "    checkReflection([Int]?.self)\n"
    "    checkReflection(text as NSString)\n"
    "    let ns = text as NSString\n"
    "    precondition(rcObjectID(ns) == ObjectIdentifier(ns))\n"
    "    precondition(rcTypeID(Any.self) == ObjectIdentifier(Any.self))\n"
    "    precondition(rcTypeID((any Comparable).self) == ObjectIdentifier((any Comparable).self))\n"
    "    checkOrdering(Int.min, Int.max)\n"
    "    checkOrdering(text, text)\n"
    "    checkOrdering(text + \"b\", text + \"a\")\n"
    "    checkOrdering(Double.nan, 1.0)\n"
    "    checkOrdering(-0.0, 0.0)\n"
    "    precondition(rcEqual([text], [text]) && rcNotEqual([text], []))\n"
    "    let log = ReflectionLog()\n"
    "    let x = ReflectionKey(value: 1, log: log)\n"
    "    let y = ReflectionKey(value: 2, log: log)\n"
    "    precondition(!rcEqual(x, y) && rcNotEqual(x, y))\n"
    "    precondition(!rcLess(x, y) && !rcLessEqual(x, y))\n"
    "    precondition(rcGreater(x, y) && rcGreaterEqual(x, y))\n"
    "    precondition(log.calls == \"==lLgG\")\n"
    "}\n";

/* Storage tests. */

static const char storage_tests[] =
    "@_silgen_name(\"rc_box_alloc\") func rcAlloc<T>(_ x: T) -> UnsafeMutableRawPointer\n"
    "@_silgen_name(\"rc_box_project\") func rcProject(_ b: UnsafeMutableRawPointer) -> UnsafeMutableRawPointer\n"
    "@_silgen_name(\"rc_box_read\") func rcRead<T>(_ b: UnsafeMutableRawPointer, _ type: T.Type) -> T\n"
    "@_silgen_name(\"rc_box_replace\") func rcReplace<T>(_ b: UnsafeMutableRawPointer, _ x: T)\n"
    "@_silgen_name(\"rc_box_release\") func rcRelease(_ b: UnsafeMutableRawPointer)\n"
    "@_silgen_name(\"rc_access_begin_read\") func rcBeginRead(_ p: UnsafeRawPointer, _ s: UnsafeMutableRawPointer)\n"
    "@_silgen_name(\"rc_access_begin_modify\") func rcBeginModify(_ p: UnsafeMutableRawPointer, _ s: UnsafeMutableRawPointer)\n"
    "@_silgen_name(\"rc_access_end\") func rcEnd(_ s: UnsafeMutableRawPointer)\n"
    "@_silgen_name(\"rc_with_read\") func rcWithRead<T, R>(_ p: UnsafePointer<T>, _ f: (T) throws -> R) rethrows -> R\n"
    "@_silgen_name(\"rc_with_modify\") func rcWithModify<T, R>(_ p: UnsafeMutablePointer<T>, _ f: (inout T) throws -> R) rethrows -> R\n"
    "private enum StorageAccessError: Error { case stopped(Int) }\n"
    "private final class StorageLifetime {\n"
    "    var drops = 0\n"
    "}\n"
    "private final class StoragePayload {\n"
    "    let owner: StorageLifetime\n"
    "    init(_ owner: StorageLifetime) { self.owner = owner }\n"
    "    deinit { owner.drops += 1 }\n"
    "}\n"
    "func testStorage() {\n"
    "    let life = StorageLifetime()\n"
    "    let owner = rcAlloc(StoragePayload(life))\n"
    "    precondition(life.drops == 0)\n"
    "    rcReplace(owner, StoragePayload(life))\n"
    "    precondition(life.drops == 1)\n"
    "    var copy: StoragePayload? = rcRead(owner, StoragePayload.self)\n"
    "    rcRelease(owner)\n"
    "    withExtendedLifetime(copy) {\n"
    "        precondition(copy?.owner === life && life.drops == 1)\n"
    "    }\n"
    "    copy = nil\n"
    "    precondition(life.drops == 2)\n"
    "\n"
    "    let empty = rcAlloc(())\n"
    "    rcReplace(empty, ())\n"
    "    rcRead(empty, Void.self)\n"
    "    rcRelease(empty)\n"
    "\n"
    "    typealias Value = (SIMD4<Double>, [String], Int)\n"
    "    let original: Value = (.init(repeating: 8), [\"old\"], 2)\n"
    "    let box = rcAlloc(original)\n"
    "    defer { rcRelease(box) }\n"
    "    let addr = rcProject(box)\n"
    "    precondition(Int(bitPattern: addr) % MemoryLayout<Value>.alignment == 0)\n"
    "    let p = addr.assumingMemoryBound(to: Value.self)\n"
    "    let record = UnsafeMutableRawPointer.allocate(byteCount: 24, alignment: 8)\n"
    "    defer { record.deallocate() }\n"
    "    rcBeginRead(addr, record)\n"
    "    let snapshot = rcWithRead(p) { x -> Value in\n"
    "        precondition(rcRead(box, Value.self).2 == x.2)\n"
    "        return x\n"
    "    }\n"
    "    rcEnd(record)\n"
    "    rcBeginModify(addr, record)\n"
    "    p.pointee.1.append(\"new\")\n"
    "    rcEnd(record)\n"
    "    precondition(snapshot.1 == [\"old\"] && rcRead(box, Value.self).1 == [\"old\", \"new\"])\n"
    "    let delta = snapshot.2\n"
    "    let updated = rcWithModify(p) { x -> Value in\n"
    "        x.2 += delta\n"
    "        return x\n"
    "    }\n"
    "    precondition(updated.2 == 4 && updated.0 == original.0)\n"
    "    do {\n"
    "        try rcWithRead(p) { x in throw StorageAccessError.stopped(x.2) }\n"
    "        preconditionFailure()\n"
    "    } catch StorageAccessError.stopped(4) {} catch { preconditionFailure() }\n"
    "    do {\n"
    "        try rcWithModify(p) { x in x.2 += 1; throw StorageAccessError.stopped(x.2) }\n"
    "        preconditionFailure()\n"
    "    } catch StorageAccessError.stopped(5) {} catch { preconditionFailure() }\n"
    "    precondition(rcRead(box, Value.self).2 == 5)\n"
    "    rcReplace(box, snapshot)\n"
    "    precondition(rcRead(box, Value.self).2 == 2)\n"
    "}\n";

/* Driver. */
static void test_preflight(void) {
    MeBuilder obj;
    me_init(&obj);
    int text = me_sec(&obj, "__TEXT", "__text", 2, S_REGULAR | S_ATTR_PURE_INSTRUCTIONS);
    me_def_here(&obj, "_rc_with_modify", text, true, false, false);
    assert(!rc_emit_all(&obj, text, "_rc_"));
    assert(!obj.secs[text].len && obj.nsyms == 1);
    int empty = me_sec(&obj, "__DATA", "__bss", 3, S_ZEROFILL);
    assert(!rc_emit_all(&obj, empty, "_rc_"));
    assert(!rc_emit(&obj, empty, "_rc_cast_is", RC_CAST_IS));
    assert(!obj.secs[empty].len && obj.nsyms == 1);
    me_free(&obj);
}

/* Compile this file with compiler/runtime_cast_emit.c, then run on arm64.
 * --emit-only leaves the object and Swift client in the build directory. */
int main(int argc, char **argv) {
    test_preflight();
    bool emit_only = argc == 2 && !strcmp(argv[1], "--emit-only");
    assert(argc == 1 || emit_only);
    char temp[] = "runtime-cast.XXXXXX";
    if (!emit_only) assert(mkdtemp(temp) && chdir(temp) == 0);
    MeBuilder obj;
    me_init(&obj);
    obj.subsections_via_symbols = true;
    int text = me_sec(&obj, "__TEXT", "__text", 2,
                      S_REGULAR | S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS);
    assert(!rc_emit(NULL, text, "_bad", RC_CAST_IS));
    assert(!rc_emit(&obj, -1, "_bad", RC_CAST_IS));
    assert(!rc_emit(&obj, text, "_bad", RC_COUNT));
    assert(!rc_emit(&obj, text, "", RC_CAST_IS));
    assert(!rc_name((RcOp)-1) && !rc_name(RC_COUNT));
    assert(!obj.secs[text].len && !obj.nsyms);
    me_undef(&obj, "_rc_cast_is");
    assert(rc_emit_all(&obj, text, "_rc_"));
    size_t size = obj.secs[text].len;
    assert(size && !rc_emit_all(&obj, text, "_rc_"));
    assert(!rc_emit(&obj, text, "_rc_cast_is", RC_CAST_IS));
    assert(obj.secs[text].len == size);
    for (int op = 0; op < RC_COUNT; ++op) {
        char name[128];
        int n = snprintf(name, sizeof(name), "_rc_%s", rc_name((RcOp)op));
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
        cast_declarations, cast_types, cast_tests, hash_tests,
        reflection_tests, reflection_checks, storage_tests
    };
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); ++i) {
        assert(fputs(parts[i], f) >= 0 && fputc('\n', f) != EOF);
    }
    assert(fputs("@main struct Client {\n"
                 "    static func main() {\n"
                 "        autoreleasepool {\n"
                 "            testCast()\n"
                 "            testHash()\n"
                 "            testReflection()\n"
                 "            testStorage()\n"
                 "        }\n"
                 "        print(\"runtime cast differential tests passed\")\n"
                 "    }\n"
                 "}\n", f) >= 0 && fclose(f) == 0);
    printf("emitted %d native helpers (%zu bytes)\n", RC_COUNT, size);
    if (emit_only) return 0;
    assert(system("timeout 5 swiftc -parse-as-library -swift-version 6 -warnings-as-errors "
                  "Client.swift Helpers.o -o client") == 0);
    assert(system("timeout 5 ./client") == 0);
    assert(!remove("Helpers.o") && !remove("Client.swift") && !remove("client"));
    assert(!chdir("..") && !rmdir(temp));
    return 0;
}
