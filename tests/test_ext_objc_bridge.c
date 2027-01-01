#include "../compiler/objc_bridge_emit.h"
#include <assert.h>
#include <unistd.h>

/* Value tests. */
static const char value_tests_0[] =
    "@_silgen_name(\"ob_string_to_objc\") func sendString(_ value: String) -> NSString\n"
    "@_silgen_name(\"ob_string_from_objc\") func takeString(_ value: NSString) -> String\n"
    "@_silgen_name(\"ob_data_to_objc\") func sendData(_ value: Data) -> NSData\n"
    "@_silgen_name(\"ob_data_from_objc\") func takeData(_ value: NSData) -> Data\n"
    "@_silgen_name(\"ob_url_to_objc\") func sendURL(_ value: URL) -> NSURL\n"
    "@_silgen_name(\"ob_url_from_objc\") func takeURL(_ value: NSURL) -> URL\n"
    "@_silgen_name(\"ob_date_to_objc\") func sendDate(_ value: Date) -> NSDate\n"
    "@_silgen_name(\"ob_date_from_objc\") func takeDate(_ value: NSDate) -> Date\n"
    "@_silgen_name(\"ob_uuid_to_objc\") func sendUUID(_ value: UUID) -> NSUUID\n"
    "@_silgen_name(\"ob_uuid_from_objc\") func takeUUID(_ value: NSUUID) -> UUID\n"
    "@_silgen_name(\"ob_int_to_objc\") func sendInt(_ value: Int) -> NSNumber\n"
    "@_silgen_name(\"ob_int_from_objc\") func takeInt(_ value: NSNumber) -> Int\n"
    "@_silgen_name(\"ob_int_conditional\") func castInt(_ value: NSNumber) -> Int?\n"
    "@_silgen_name(\"ob_double_to_objc\") func sendDouble(_ value: Double) -> NSNumber\n"
    "@_silgen_name(\"ob_double_from_objc\") func takeDouble(_ value: NSNumber) -> Double\n"
    "@_silgen_name(\"ob_double_conditional\") func castDouble(_ value: NSNumber) -> Double?\n"
    "@_silgen_name(\"ob_bool_to_objc\") func sendBool(_ value: Bool) -> NSNumber\n"
    "@_silgen_name(\"ob_bool_from_objc\") func takeBool(_ value: NSNumber) -> Bool\n"
    "@_silgen_name(\"ob_bool_conditional\") func castBool(_ value: NSNumber) -> Bool?\n";

static const char value_tests_1[] =
    "func testValue() {\n"
    "    let unicode = \"e\\u{301}\\0👩🏽‍💻किताब🇮🇳\"\n"
    "    for s in [\"\", \"ascii\", \"0123456789abcde\", unicode, String(repeating: unicode, count: 1024)] {\n"
    "        let obj = sendString(s)\n"
    "        precondition(obj.isEqual(to: s))\n"
    "        precondition(Array(takeString(obj).utf8) == Array(s.utf8))\n"
    "        precondition(takeString(s as NSString) == s)\n"
    "    }\n"
    "    let mutable = NSMutableString(string: unicode)\n"
    "    let copy = takeString(mutable)\n"
    "    mutable.append(\"!\")\n"
    "    precondition(copy == unicode)\n"
    "    let payload = Data((0..<8192).map { UInt8(truncatingIfNeeded: $0) })\n"
    "    for bytes in [Data(), Data([0,255]), payload[33..<49], payload[15..<8000]] {\n"
    "        let data = sendData(bytes)\n"
    "        precondition(data.isEqual(to: bytes) && takeData(data) == bytes)\n"
    "        precondition(takeData(bytes as NSData) == bytes)\n"
    "    }\n"
    "    let buffer = NSMutableData(data: payload)\n"
    "    let saved = takeData(buffer)\n"
    "    buffer.length = 0\n"
    "    precondition(saved == payload)\n"
    "    let base = URL(string: \"test://unit.invalid/base/\")!\n"
    "    for u in [base, URL(string: \"a%20b?q=e%CC%81#fragment\", relativeTo: base)!,\n"
    "              URL(fileURLWithPath: \"/tmp/é x\")] {\n"
    "        let ref = sendURL(u)\n"
    "        precondition(ref.isEqual(u as NSURL))\n"
    "        precondition(takeURL(ref) == u && takeURL(u as NSURL).absoluteString == u.absoluteString)\n"
    "    }\n"
    "    for n in [-31415926.125, -1.0, 0, 0.125, 1000000000.5] {\n"
    "        let d = Date(timeIntervalSinceReferenceDate: n)\n"
    "        let obj = sendDate(d)\n"
    "        precondition(obj.timeIntervalSinceReferenceDate == n && takeDate(obj) == d)\n"
    "        precondition(takeDate(d as NSDate) == d)\n"
    "    }\n"
    "    for u in [UUID(), UUID(uuidString: \"00000000-0000-0000-0000-000000000000\")!] {\n"
    "        let ref = sendUUID(u)\n"
    "        precondition(ref.uuidString == u.uuidString && takeUUID(ref) == u)\n"
    "        precondition(takeUUID(u as NSUUID) == u)\n"
    "    }\n"
    "}\n";

static const char value_tests_2[] =
    "private func equalDouble(_ lhs: Double?, _ rhs: Double?) -> Bool {\n"
    "    switch (lhs, rhs) {\n"
    "    case (nil,nil): return true\n"
    "    case let (a?,b?): return a.bitPattern == b.bitPattern || (a.isNaN && b.isNaN)\n"
    "    default: return false\n"
    "    }\n"
    "}\n"
    "\n"
    "func testNumber() {\n"
    "    for i in [Int.min, -42, -1, 0, 1, 2, 42, 1 << 53 | 1, Int.max] {\n"
    "        let obj = sendInt(i)\n"
    "        precondition(obj == (i as NSNumber) && takeInt(obj) == i && castInt(obj) == i)\n"
    "    }\n"
    "    for d in [-Double.infinity, -1234.75, -0.0, 0.0, .leastNonzeroMagnitude,\n"
    "              3.125, .greatestFiniteMagnitude, .infinity, .nan] {\n"
    "        let obj = sendDouble(d)\n"
    "        let ref = d as NSNumber\n"
    "        precondition(equalDouble(obj.doubleValue, ref.doubleValue))\n"
    "        precondition(equalDouble(takeDouble(obj), (ref as! Double)))\n"
    "        precondition(equalDouble(castDouble(obj), ref as? Double))\n"
    "    }\n"
    "    for b in [false, true] {\n"
    "        let obj = sendBool(b)\n"
    "        precondition(obj === (b as NSNumber) && takeBool(obj) == b && castBool(obj) == b)\n"
    "    }\n"
    "    let numbers: [NSNumber] = [false, true, 0, 1, 2, -1, -1.25, 0.0, 1.0, 2.5,\n"
    "         NSNumber(value: UInt64.max), NSNumber(value: Double.nan), NSNumber(value: Double.infinity),\n"
    "         NSNumber(value: Int.max), NSDecimalNumber(string: \"12345678.125\")]\n"
    "    for n in numbers {\n"
    "        precondition(castBool(n) == (n as? Bool))\n"
    "        precondition(castInt(n) == (n as? Int))\n"
    "        precondition(equalDouble(castDouble(n), n as? Double))\n"
    "    }\n"
    "}\n";

static const char value_tests_3[] =
    "@_cdecl(\"bridgeRoundTrip\")\n"
    "public func bridgeRoundTrip(_ x: AnyObject, _ kind: Int) -> AnyObject {\n"
    "    switch kind {\n"
    "    case 0: return sendString(takeString(x as! NSString))\n"
    "    case 1: return sendData(takeData(x as! NSData))\n"
    "    case 2: return sendURL(takeURL(x as! NSURL))\n"
    "    case 3: return sendDate(takeDate(x as! NSDate))\n"
    "    case 4: return sendUUID(takeUUID(x as! NSUUID))\n"
    "    case 5: return sendInt(takeInt(x as! NSNumber))\n"
    "    case 6: return sendDouble(takeDouble(x as! NSNumber))\n"
    "    case 7: return sendBool(takeBool(x as! NSNumber))\n"
    "    case 8: return bridgeIntArray(readIntArray(x as! NSArray))\n"
    "    case 9: return bridgeStringArray(readStringArray(x as! NSArray))\n"
    "    case 10: return bridgeIntDict(readIntDict(x as! NSDictionary))\n"
    "    case 11: return bridgeStringDict(readStringDict(x as! NSDictionary))\n"
    "    case 12: return obErrorTo(obErrorFrom(x as! NSError))\n"
    "    default: preconditionFailure()\n"
    "    }\n"
    "}\n"
    "\n"
    "@_cdecl(\"bridgeCapture\")\n"
    "public func bridgeCapture(_ x: @escaping @convention(block) (Int) -> Int) -> @convention(block) (Int) -> Int {\n"
    "    let f = obFromBlock(x)\n"
    "    return obToBlock { f($0) &+ 1 }\n"
    "}\n"
    "\n"
    "@_cdecl(\"bridgeResult\")\n"
    "public func bridgeResult(\n"
    "    _ block: @escaping @convention(block) (AnyObject?, NSError?) -> Void\n"
    ") -> @convention(block) (AnyObject?, NSError?) -> Void {\n"
    "    let callback = fromResult(block)\n"
    "    return toResult { object, error in callback(object, error) }\n"
    "}\n"
    "\n"
    "@_silgen_name(\"testNative\") func testNative() -> Int\n";

/* Collection tests. */
static const char collection_tests[] =
    "@_silgen_name(\"ob_array_int_to_objc\") func bridgeIntArray(_ x: [Int]) -> NSArray\n"
    "@_silgen_name(\"ob_array_int_from_objc\") func readIntArray(_ x: NSArray) -> [Int]\n"
    "@_silgen_name(\"ob_array_int_conditional\") func castIntArray(_ x: NSArray) -> [Int]?\n"
    "@_silgen_name(\"ob_array_string_to_objc\") func bridgeStringArray(_ x: [String]) -> NSArray\n"
    "@_silgen_name(\"ob_array_string_from_objc\") func readStringArray(_ x: NSArray) -> [String]\n"
    "@_silgen_name(\"ob_array_string_conditional\") func castStringArray(_ x: NSArray) -> [String]?\n"
    "@_silgen_name(\"ob_dictionary_int_to_objc\") func bridgeIntDict(_ x: [String:Int]) -> NSDictionary\n"
    "@_silgen_name(\"ob_dictionary_int_from_objc\") func readIntDict(_ x: NSDictionary) -> [String:Int]\n"
    "@_silgen_name(\"ob_dictionary_int_conditional\") func castIntDict(_ x: NSDictionary) -> [String:Int]?\n"
    "@_silgen_name(\"ob_dictionary_string_to_objc\") func bridgeStringDict(_ x: [String:String]) -> NSDictionary\n"
    "@_silgen_name(\"ob_dictionary_string_from_objc\") func readStringDict(_ x: NSDictionary) -> [String:String]\n"
    "@_silgen_name(\"ob_dictionary_string_conditional\") func castStringDict(_ x: NSDictionary) -> [String:String]?\n"
    "\n"
    "func testCollection() {\n"
    "    let long = String(repeating: \"é🌕\", count: 24)\n"
    "    let ints = [Int.min, -1, 0, 0, 1, Int.max]\n"
    "    let strings = [\"\", \"a\\0b\", \"e\\u{301}\", long, long]\n"
    "    for input in [[], ints, Array(-256...255)] {\n"
    "        let array = bridgeIntArray(input)\n"
    "        precondition(array.isEqual(to: input) && readIntArray(array) == input && castIntArray(array) == input)\n"
    "    }\n"
    "    for input in [[], strings] {\n"
    "        let array = bridgeStringArray(input)\n"
    "        precondition(array.isEqual(to: input) && readStringArray(array) == input && castStringArray(array) == input)\n"
    "    }\n"
    "    let numeric = [\"\": Int.max, long: Int.min, \"zero\": 0]\n"
    "    let textual = [\"\": long, long: \"😺\", \"hello\": \"\"]\n"
    "    for input in [[:], numeric] {\n"
    "        let d = bridgeIntDict(input)\n"
    "        precondition(d.isEqual(to: input) && readIntDict(d) == input && castIntDict(d) == input)\n"
    "    }\n"
    "    for input in [[:], textual] {\n"
    "        let d = bridgeStringDict(input)\n"
    "        precondition(d.isEqual(to: input) && readStringDict(d) == input && castStringDict(d) == input)\n"
    "    }\n"
    "\n"
    "    for _ in 0..<32 {\n"
    "        autoreleasepool {\n"
    "            let a = NSMutableArray(array: strings)\n"
    "            var copy = readStringArray(a)\n"
    "            let preserved = bridgeStringArray(copy)\n"
    "            a.removeAllObjects()\n"
    "            precondition(copy == strings)\n"
    "            copy.append(\"another\")\n"
    "            precondition(readStringArray(preserved) == strings && a.count == 0)\n"
    "            let d = NSMutableDictionary(dictionary: numeric)\n"
    "            var other = readIntDict(d)\n"
    "            let prior = bridgeIntDict(other)\n"
    "            d.removeAllObjects()\n"
    "            precondition(other == numeric)\n"
    "            other[\"zero\"] = 8\n"
    "            precondition(readIntDict(prior) == numeric && d.count == 0)\n"
    "        }\n"
    "    }\n"
    "    let kept = autoreleasepool {\n"
    "        bridgeStringDict([\"name\": String(repeating: \"xy\", count: 70)])\n"
    "    }\n"
    "    precondition(readStringDict(kept)[\"name\"] == String(repeating: \"xy\", count: 70))\n"
    "    let retained = autoreleasepool {\n"
    "        readIntArray(NSArray(array: ints))\n"
    "    }\n"
    "    precondition(retained == ints)\n"
    "    let arrays: [NSArray] = [[1, \"bad\"], [NSNull()], [1.5], [true, 42], [\"ok\", 3], [UInt64.max]]\n"
    "    for a in arrays {\n"
    "        precondition(castIntArray(a) == (a as? [Int]))\n"
    "        precondition(castStringArray(a) == (a as? [String]))\n"
    "    }\n"
    "    let dicts: [NSDictionary] = [[0: \"bad\"], [\"n\": 1.5], [\"n\": NSNull()], [\"a\": \"s\", \"b\": 2]]\n"
    "    for d in dicts {\n"
    "        precondition(castIntDict(d) == (d as? [String:Int]))\n"
    "        precondition(castStringDict(d) == (d as? [String:String]))\n"
    "    }\n"
    "}\n";

/* Error tests. */
static const char error_tests[] =
    "@_silgen_name(\"ob_error_to_objc\") func obErrorTo(_ error: any Error) -> NSError\n"
    "@_silgen_name(\"ob_error_from_objc\") func obErrorFrom(_ error: NSError) -> any Error\n"
    "@_silgen_name(\"ob_error_throw\") func obThrow(_ error: NSError) throws\n"
    "@_silgen_name(\"ob_error_domain\") func obDomain(_ error: NSError) -> String\n"
    "@_silgen_name(\"ob_error_code\") func obCode(_ error: NSError) -> Int\n"
    "@_silgen_name(\"ob_error_description\") func obDescription(_ error: NSError) -> String\n"
    "\n"
    "private struct ProbeError: CustomNSError {\n"
    "    let errorCode: Int\n"
    "    static let errorDomain = \"probe.é.故障\"\n"
    "    var errorUserInfo: [String: Any] {\n"
    "        [NSLocalizedDescriptionKey: \"failure \\(errorCode)\", \"number\": errorCode]\n"
    "    }\n"
    "}\n"
    "\n"
    "private final class DynamicProbeError: NSError, @unchecked Sendable {\n"
    "    override var domain: String { \"dynamic-\\(super.domain)\" }\n"
    "    override var code: Int { super.code &+ 41 }\n"
    "    override var localizedDescription: String { \"custom \\(code)\" }\n"
    "}\n"
    "\n"
    "func testError() {\n"
    "    func check(_ object: NSError) {\n"
    "        let erased = obErrorFrom(object)\n"
    "        precondition(obErrorTo(erased) === object)\n"
    "        precondition(obDomain(object) == object.domain)\n"
    "        precondition(obCode(object) == object.code)\n"
    "        precondition(obDescription(object) == object.localizedDescription)\n"
    "        do {\n"
    "            try obThrow(object)\n"
    "            preconditionFailure(\"missing thrown error\")\n"
    "        } catch {\n"
    "            precondition((error as NSError) === object)\n"
    "        }\n"
    "    }\n"
    "    for n in [Int.min, -93, 0, 42, Int.max] {\n"
    "        autoreleasepool {\n"
    "            let text = String(repeating: \"message \\(n) é🚀\", count: 10)\n"
    "            let object = NSError(domain: \"probe.\\(n)\", code: n,\n"
    "                                 userInfo: [NSLocalizedDescriptionKey: text])\n"
    "            check(object)\n"
    "            precondition(obDescription(object) == text)\n"
    "            check(DynamicProbeError(domain: \"override\", code: n, userInfo: nil))\n"
    "            let native: any Error = ProbeError(errorCode: n)\n"
    "            let bridged = obErrorTo(native), expected = native as NSError\n"
    "            precondition(obDomain(bridged) == expected.domain && obCode(bridged) == expected.code)\n"
    "            precondition(obDescription(bridged) == expected.localizedDescription)\n"
    "            precondition(bridged.userInfo[\"number\"] as? Int == n)\n"
    "        }\n"
    "    }\n"
    "    for n in 0..<64 {\n"
    "        let kept: any Error = autoreleasepool {\n"
    "            obErrorFrom(NSError(domain: \"kept\", code: n, userInfo: nil))\n"
    "        }\n"
    "        let object = obErrorTo(kept)\n"
    "        precondition(object.domain == \"kept\" && object.code == n)\n"
    "    }\n"
    "}\n";

/* Block tests. */

static const char block_tests[] =
    "typealias OBIntBlock = @convention(block) (Int) -> Int\n"
    "@_silgen_name(\"ob_block_to_objc\")\n"
    "func obToBlock(_ f: @escaping (Int) -> Int) -> OBIntBlock\n"
    "@_silgen_name(\"ob_block_from_objc\")\n"
    "func obFromBlock(_ b: @escaping OBIntBlock) -> (Int) -> Int\n"
    "@_silgen_name(\"ob_block_invoke\")\n"
    "func obInvoke(_ b: OBIntBlock, _ x: Int) -> Int\n"
    "\n"
    "private final class BlockLifetime { var released = 0 }\n"
    "private final class BlockCapture {\n"
    "    let owner: BlockLifetime\n"
    "    var value: Int\n"
    "    init(_ owner: BlockLifetime, _ x: Int) { self.owner = owner; value = x }\n"
    "    func add(_ x: Int) -> Int { value &+= x; return value }\n"
    "    deinit { owner.released += 1 }\n"
    "}\n"
    "\n"
    "@inline(never) private func makeBlock(_ life: BlockLifetime, _ x: Int) -> OBIntBlock {\n"
    "    let token = BlockCapture(life, x)\n"
    "    return obToBlock { token.add($0) }\n"
    "}\n"
    "@inline(never) private func makeFunction(_ life: BlockLifetime, _ x: Int) -> (Int) -> Int {\n"
    "    let token = BlockCapture(life, x)\n"
    "    let block: OBIntBlock = { token.add($0) }\n"
    "    return obFromBlock(block)\n"
    "}\n"
    "@inline(never) private func useBlocks(_ owner: BlockLifetime, _ bias: Int) {\n"
    "    let block = makeBlock(owner, bias)\n"
    "    let callback = makeFunction(owner, bias)\n"
    "    let roundTrip = obFromBlock(block)\n"
    "    let nested = obToBlock(callback)\n"
    "    var expected = bias\n"
    "    for v in [Int.min, -3, 0, 2, Int.max] {\n"
    "        expected &+= v\n"
    "        precondition(block(v) == expected)\n"
    "        precondition(callback(v) == expected)\n"
    "        expected &+= v\n"
    "        precondition(roundTrip(v) == expected)\n"
    "        precondition(obInvoke(nested, v) == expected)\n"
    "    }\n"
    "}\n"
    "func testBlock() {\n"
    "    let life = BlockLifetime()\n"
    "    for i in 0..<64 {\n"
    "        useBlocks(life, i)\n"
    "        precondition(life.released == 2 * (i + 1))\n"
    "    }\n"
    "    let global: OBIntBlock = { $0 &* 3 }\n"
    "    precondition(obInvoke(global, 7) == 21)\n"
    "    precondition(obFromBlock(global)(-3) == -9)\n"
    "    precondition(obToBlock { $0 &* $0 }(9) == 81)\n"
    "}\n";

static const char completion_tests[] =
    "typealias OBDone = @convention(block) () -> Void\n"
    "@_silgen_name(\"ob_void_to_objc\") func toDone(_ f: @escaping () -> Void) -> OBDone\n"
    "@_silgen_name(\"ob_void_from_objc\") func fromDone(_ b: @escaping OBDone) -> () -> Void\n"
    "@_silgen_name(\"ob_void_invoke\") func callDone(_ b: OBDone)\n"
    "typealias OBIntSink = @convention(block) (Int) -> Void\n"
    "@_silgen_name(\"ob_int_void_to_objc\") func toIntSink(_ f: @escaping (Int) -> Void) -> OBIntSink\n"
    "@_silgen_name(\"ob_int_void_from_objc\") func fromIntSink(_ b: @escaping OBIntSink) -> (Int) -> Void\n"
    "@_silgen_name(\"ob_int_void_invoke\") func callIntSink(_ b: OBIntSink, _ x0: Int)\n"
    "typealias OBFlag = @convention(block) (Bool) -> Void\n"
    "@_silgen_name(\"ob_bool_void_to_objc\") func toFlag(_ f: @escaping (Bool) -> Void) -> OBFlag\n"
    "@_silgen_name(\"ob_bool_void_from_objc\") func fromFlag(_ b: @escaping OBFlag) -> (Bool) -> Void\n"
    "@_silgen_name(\"ob_bool_void_invoke\") func callFlag(_ b: OBFlag, _ x0: Bool)\n"
    "typealias OBObject = @convention(block) (AnyObject?) -> Void\n"
    "@_silgen_name(\"ob_object_to_objc\") func toObject(_ f: @escaping (AnyObject?) -> Void) -> OBObject\n"
    "@_silgen_name(\"ob_object_from_objc\") func fromObject(_ b: @escaping OBObject) -> (AnyObject?) -> Void\n"
    "@_silgen_name(\"ob_object_invoke\") func callObject(_ b: OBObject, _ x0: AnyObject?)\n"
    "typealias OBResult = @convention(block) (AnyObject?, NSError?) -> Void\n"
    "@_silgen_name(\"ob_result_to_objc\") func toResult(_ f: @escaping (AnyObject?, NSError?) -> Void) -> OBResult\n"
    "@_silgen_name(\"ob_result_from_objc\") func fromResult(_ b: @escaping OBResult) -> (AnyObject?, NSError?) -> Void\n"
    "@_silgen_name(\"ob_result_invoke\") func callResult(_ b: OBResult, _ x0: AnyObject?, _ x1: NSError?)\n"
    "\n"
    "private final class CompletionState {\n"
    "    var calls = 0\n"
    "    var object: AnyObject?\n"
    "    var error: NSError?\n"
    "}\n"
    "@inline(never) private func nestedResult(_ life: BlockLifetime, _ state: CompletionState) -> OBResult {\n"
    "    let token = BlockCapture(life, 0)\n"
    "    let tick = toDone { token.value &+= 1 }\n"
    "    let add = fromIntSink(toIntSink { token.value &+= $0; callDone(tick) })\n"
    "    let choose = toFlag { add($0 ? 9 : 4) }\n"
    "    let receive = fromObject(toObject {\n"
    "        state.object = $0\n"
    "        callFlag(choose, $0 != nil)\n"
    "    })\n"
    "    return toResult { object, error in\n"
    "        let before = token.value\n"
    "        receive(object)\n"
    "        if error != nil { add(99) }\n"
    "        precondition(token.value == before + (object == nil ? 5 : 10) + (error == nil ? 0 : 100))\n"
    "        state.error = error\n"
    "        state.calls += 1\n"
    "    }\n"
    "}\n"
    "@inline(never) private func useCompletion(_ life: BlockLifetime) {\n"
    "    let state = CompletionState()\n"
    "    let send = nestedResult(life, state)\n"
    "    let object = NSObject()\n"
    "    let failure = NSError(domain: \"completion\", code: -71)\n"
    "    callResult(send, object, nil)\n"
    "    precondition(state.object === object && state.error == nil)\n"
    "    fromResult(send)(nil, failure)\n"
    "    precondition(state.object == nil && state.error === failure)\n"
    "    send(nil, nil)\n"
    "    precondition(state.object == nil && state.error == nil)\n"
    "    let native: OBResult = { callResult(send, $0, $1) }\n"
    "    callResult(toResult(fromResult(native)), object, failure)\n"
    "    precondition(state.calls == 4 && state.object === object && state.error === failure)\n"
    "}\n"
    "func testCompletion() {\n"
    "    let life = BlockLifetime()\n"
    "    for i in 1...64 {\n"
    "        useCompletion(life)\n"
    "        precondition(life.released == i)\n"
    "    }\n"
    "    var values: [Int] = []\n"
    "    let record = toIntSink { values.append($0) }\n"
    "    let flag = fromFlag(toFlag { callIntSink(record, $0 ? Int.max : Int.min) })\n"
    "    fromDone(toDone { flag(false); flag(true) })()\n"
    "    callObject(toObject { _ in callIntSink(record, 0) }, nil)\n"
    "    precondition(values == [Int.min, Int.max, 0])\n"
    "}\n";

/* Driver. */
static const char native_tests[] =
    "#import <Foundation/Foundation.h>\n"
    "\n"
    "typedef NSInteger (^IntBlock)(NSInteger);\n"
    "typedef void (^ResultBlock)(id, NSError *);\n"
    "extern ResultBlock bridgeResult(ResultBlock);\n"
    "extern id bridgeRoundTrip(id, NSInteger);\n"
    "extern IntBlock bridgeCapture(IntBlock);\n"
    "extern NSInteger ob_block_invoke(IntBlock, NSInteger) __attribute__((swiftcall));\n"
    "extern NSInteger ob_error_code(NSError *) __attribute__((swiftcall));\n"
    "extern NSInteger ob_int_from_objc(NSNumber *) __attribute__((swiftcall));\n"
    "extern double ob_double_from_objc(NSNumber *) __attribute__((swiftcall));\n"
    "\n"
    "extern void ob_void_invoke(void (^)(void)) __attribute__((swiftcall));\n"
    "extern void ob_int_void_invoke(void (^)(NSInteger), NSInteger) __attribute__((swiftcall));\n"
    "extern void ob_bool_void_invoke(void (^)(_Bool), _Bool) __attribute__((swiftcall));\n"
    "extern void ob_object_invoke(void (^)(id), id) __attribute__((swiftcall));\n"
    "extern void ob_result_invoke(void (^)(id, NSError *), id, NSError *) __attribute__((swiftcall));\n"
    "\n"
    "static IntBlock makeCapture(NSInteger n) {\n"
    "    NSString *s = [NSString stringWithFormat:@\"capture-%ld\", (long)n];\n"
    "    return bridgeCapture(^NSInteger(NSInteger x) {\n"
    "        return x + (NSInteger)s.length + n;\n"
    "    });\n"
    "}\n"
    "\n"
    "NSInteger testNative(void) {\n"
    "    @autoreleasepool {\n"
    "        NSError *failure = [NSError errorWithDomain:@\"bridge\" code:-17\n"
    "                    userInfo:@{NSLocalizedDescriptionKey: @\"échec\"}];\n"
    "        NSArray *values = @[\n"
    "            [@\"e\\u0301👩🏾‍💻\" mutableCopy], [@\"data\" dataUsingEncoding:NSUTF8StringEncoding],\n"
    "            [NSURL URLWithString:@\"test://unit.invalid/%C3%A9\"],\n"
    "            [NSDate dateWithTimeIntervalSinceReferenceDate:-0.25],\n"
    "            [NSUUID UUID], @(-57), @(-0.25), @YES, @[@1, @2, @3], @[@\"\", @\"déjà\"],\n"
    "            @{@\"a\": @2, @\"b\": @(-1)}, @{@\"c\": @\"value\"}, failure\n"
    "        ];\n"
    "        for (NSInteger i = 0; i < (NSInteger)values.count; ++i) {\n"
    "            id after = bridgeRoundTrip(values[i], i);\n"
    "            if (![after isEqual:values[i]]) return i + 1;\n"
    "            if (i == 12 && after != failure) return 14;\n"
    "        }\n"
    "        __block NSInteger count = 0;\n"
    "        ob_void_invoke(^{ ++count; });\n"
    "        ob_int_void_invoke(^(NSInteger n) { count += n; }, -3);\n"
    "        ob_bool_void_invoke(^(_Bool b) { if (b) count += 4; }, 1);\n"
    "        ob_object_invoke(^(id x) { if (x == values[2]) count += 8; }, values[2]);\n"
    "        ob_result_invoke(^(id x, NSError *e) {\n"
    "            if (x == values[1] && e == failure) count += 16;\n"
    "        }, values[1], failure);\n"
    "        ob_result_invoke(^(id x, NSError *e) {\n"
    "            if (x == nil && e == nil) count += 32;\n"
    "        }, nil, nil);\n"
    "        ResultBlock roundTrip;\n"
    "        @autoreleasepool {\n"
    "            roundTrip = [bridgeResult(^(id x, NSError *e) {\n"
    "                if (x == values[2] && e == failure) count += 64;\n"
    "            }) copy];\n"
    "        }\n"
    "        roundTrip(values[2], failure);\n"
    "        if (count != 122) return 18;\n"
    "        if (ob_error_code(failure) != -17 || ob_int_from_objc(@(-57)) != -57 ||\n"
    "            ob_double_from_objc(@(-0.25)) != -0.25) return 15;\n"
    "    }\n"
    "    for (NSInteger n = 0; n != 96; ++n) {\n"
    "        IntBlock b;\n"
    "        @autoreleasepool { b = [makeCapture(n) copy]; }\n"
    "        NSInteger expected = 5 + (n < 10 ? 9 : 10) + n + 1;\n"
    "        if (b(5) != expected || ob_block_invoke(b, 5) != expected) return 16;\n"
    "        if (ob_block_invoke(^NSInteger(NSInteger x) { return x + n; }, 4) != n + 4) return 17;\n"
    "    }\n"
    "    return 0;\n"
    "}\n";

/* The same op can be emitted for different captured function types in
 * one object. Compare each descriptor's signature with the ABI encoding. */
static void emit_completions(MeBuilder *m, int text) {
    static const char *const stems[] = {
        "block", "void", "int_void", "bool_void", "object", "result"
    };
    static const char *const encodings[] = {
        "q16@?0q8", "v8@?0", "v16@?0q8", "v12@?0B8", "v16@?0@8", "v24@?0@8@\"NSError\"16"
    };
    _Static_assert(sizeof(stems) / sizeof(stems[0]) == OB_COMPLETION_COUNT, "signature list");
    _Static_assert(sizeof(encodings) / sizeof(encodings[0]) == OB_COMPLETION_COUNT, "encoding list");
    int data = me_sec(m, "__DATA", "__const", 3, S_REGULAR);
    assert(data >= 0);
    MeSec *s = &m->secs[data];
    size_t offset = 0;
    for (int i = 0; i < OB_COMPLETION_COUNT; ++i) {
        if (i != OB_COMPLETION_INT) {
            for (int op = OB_BLOCK_TO_OBJC; op <= OB_BLOCK_INVOKE; ++op) {
                char name[64];
                const char *suffix = ob_name((ObOp)op) + strlen("block_");
                int n = snprintf(name, sizeof(name), "_ob_%s_%s", stems[i], suffix);
                assert(n > 0 && (size_t)n < sizeof(name));
                assert(ob_emit_completion(m, text, name, (ObOp)op, (ObCompletion)i));
                assert(!ob_emit_completion(m, text, name, (ObOp)op, (ObCompletion)i));
            }
        }
        offset = me_align_up(offset, 8);
        size_t bytes = strlen(encodings[i]) + 1;
        assert(s->len >= offset + 40 + bytes);
        assert(!memcmp(s->data + offset + 40, encodings[i], bytes));
        offset += 40 + bytes;
    }
    assert(s->nrels == 3 * OB_COMPLETION_COUNT);
}

static void test_preflight(void) {
    MeBuilder obj;
    me_init(&obj);
    int text = me_sec(&obj, "__TEXT", "__text", 2, S_REGULAR | S_ATTR_PURE_INSTRUCTIONS);
    int constants = me_sec(&obj, "__DATA", "__const", 3, S_REGULAR);
    assert(!ob_emit_completion(&obj, text, "_bad", OB_INT_TO_OBJC, OB_COMPLETION_VOID));
    assert(!ob_emit_completion(&obj, text, "_bad", OB_BLOCK_INVOKE, OB_COMPLETION_COUNT));
    assert(!ob_emit_completion(&obj, text, "_bad", OB_BLOCK_INVOKE, (ObCompletion)-1));
    me_def_here(&obj, "_ob_block_invoke", text, true, false, false);
    assert(!ob_emit_all(&obj, text, "_ob_"));
    assert(!ob_emit(&obj, constants, "_other", OB_BLOCK_TO_OBJC));
    assert(!obj.secs[text].len && !obj.secs[constants].len && obj.nsyms == 1);
    me_free(&obj);

    me_init(&obj);
    text = me_sec(&obj, "__TEXT", "__text", 2, S_REGULAR | S_ATTR_PURE_INSTRUCTIONS);
    int empty = me_sec(&obj, "__DATA", "__const", 3, S_ZEROFILL);
    assert(!ob_emit_all(&obj, text, "_ob_"));
    assert(!ob_emit(&obj, empty, "_ob_int_to_objc", OB_INT_TO_OBJC));
    assert(!obj.nsyms && !obj.secs[text].len && !obj.secs[empty].len);
    me_free(&obj);

    me_init(&obj);
    text = me_sec(&obj, "__TEXT", "__text", 2, S_REGULAR | S_ATTR_PURE_INSTRUCTIONS);
    for (int i = 1; i < ME_MAX_SECS; ++i) {
        char name[17];
        snprintf(name, sizeof(name), "__s%d", i);
        assert(me_sec(&obj, "__DATA", name, 0, S_REGULAR) == i);
    }
    assert(!ob_emit_all(&obj, text, "_ob_"));
    assert(!obj.nsyms && !obj.secs[text].len && obj.nsecs == ME_MAX_SECS);
    assert(ob_emit(&obj, text, "_one", OB_INT_TO_OBJC));
    assert(!ob_emit(&obj, text, "_one", OB_INT_TO_OBJC));
    me_free(&obj);
}

/* Compile this file with compiler/objc_bridge_emit.c, then run on arm64.
 * --emit-only leaves the object and client sources in the build directory. */
int main(int argc, char **argv) {
    test_preflight();
    bool emit_only = argc == 2 && !strcmp(argv[1], "--emit-only");
    assert(argc == 1 || emit_only);
    char temp[] = "objc-bridge.XXXXXX";
    if (!emit_only) assert(mkdtemp(temp) && chdir(temp) == 0);
    MeBuilder obj;
    me_init(&obj);
    obj.subsections_via_symbols = true;
    int text = me_sec(&obj, "__TEXT", "__text", 2,
                      S_REGULAR | S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS);
    assert(!ob_emit(NULL, text, "_bad", OB_INT_TO_OBJC));
    assert(!ob_emit(&obj, -1, "_bad", OB_INT_TO_OBJC));
    assert(!ob_emit(&obj, text, "_bad", OB_COUNT));
    assert(!ob_emit(&obj, text, "", OB_INT_TO_OBJC));
    assert(!ob_name((ObOp)-1) && !ob_name(OB_COUNT));
    assert(!obj.secs[text].len && !obj.nsyms);
    me_undef(&obj, "_ob_string_to_objc");
    assert(ob_emit_all(&obj, text, "_ob_"));
    emit_completions(&obj, text);
    size_t size = obj.secs[text].len;
    assert(size && !ob_emit_all(&obj, text, "_ob_"));
    assert(!ob_emit(&obj, text, "_ob_int_to_objc", OB_INT_TO_OBJC));
    assert(obj.secs[text].len == size);
    for (int op = 0; op < OB_COUNT; ++op) {
        char name[128];
        int n = snprintf(name, sizeof(name), "_ob_%s", ob_name((ObOp)op));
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
        value_tests_0, value_tests_1, value_tests_2, value_tests_3,
        collection_tests, error_tests, block_tests, completion_tests
    };
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); ++i) {
        assert(fputs(parts[i], f) >= 0 && fputc('\n', f) != EOF);
    }
    assert(fputs("@main struct Client {\n"
                 "    static func main() {\n"
                 "        autoreleasepool {\n"
                 "            testValue()\n"
                 "            testNumber()\n"
                 "            testCollection()\n"
                 "            testError()\n"
                 "            testBlock()\n"
                 "            testCompletion()\n"
                 "            precondition(testNative() == 0)\n"
                 "        }\n"
                 "        print(\"bridge differential tests passed\")\n"
                 "    }\n"
                 "}\n", f) >= 0 && fclose(f) == 0);
    f = fopen("Native.m", "w");
    assert(f && fputs(native_tests, f) >= 0 && fclose(f) == 0);
    printf("emitted %d native bridges (%zu bytes)\n", OB_COUNT + (OB_COMPLETION_COUNT - 1) * 3, size);
    if (emit_only) return 0;
    assert(system("timeout 5 clang -fobjc-arc -fblocks -Wall -Wextra -Werror -c Native.m -o Native.o") == 0);
    assert(system("timeout 5 swiftc -parse-as-library -swift-version 6 -warnings-as-errors "
                  "Client.swift Helpers.o Native.o -o client") == 0);
    assert(system("timeout 5 ./client") == 0);
    assert(!remove("Helpers.o") && !remove("Client.swift") && !remove("client"));
    assert(!remove("Native.o") && !remove("Native.m"));
    assert(!chdir("..") && !rmdir(temp));
    return 0;
}
