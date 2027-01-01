#include "../compiler/net_cache_emit.h"
#include <assert.h>
#include <unistd.h>

/* Http tests. */

static const char http_tests[] =
    "@_silgen_name(\"nc_request_create\") func ncRequestCreate(_ url: URL) -> URLRequest\n"
    "@_silgen_name(\"nc_request_url\") func ncRequestUrl(_ r: URLRequest) -> URL?\n"
    "@_silgen_name(\"nc_request_set_method\") func ncRequestSetMethod(_ r: inout URLRequest, _ method: String?)\n"
    "@_silgen_name(\"nc_request_method\") func ncRequestMethod(_ r: URLRequest) -> String?\n"
    "@_silgen_name(\"nc_request_set_header\") func ncRequestSetHeader(_ r: inout URLRequest, _ field: String, _ value: String?)\n"
    "@_silgen_name(\"nc_request_add_header\") func ncRequestAddHeader(_ r: inout URLRequest, _ field: String, _ value: String)\n"
    "@_silgen_name(\"nc_request_header\") func ncRequestHeader(_ r: URLRequest, _ field: String) -> String?\n"
    "@_silgen_name(\"nc_request_set_timeout\") func ncRequestSetTimeout(_ r: inout URLRequest, _ seconds: TimeInterval)\n"
    "@_silgen_name(\"nc_request_timeout\") func ncRequestTimeout(_ r: URLRequest) -> TimeInterval\n"
    "@_silgen_name(\"nc_request_set_policy\") func ncRequestSetPolicy(_ r: inout URLRequest, _ policy: URLRequest.CachePolicy)\n"
    "@_silgen_name(\"nc_request_policy\") func ncRequestPolicy(_ r: URLRequest) -> URLRequest.CachePolicy\n"
    "@_silgen_name(\"nc_request_set_body\") func ncRequestSetBody(_ r: inout URLRequest, _ data: Data?)\n"
    "@_silgen_name(\"nc_request_body\") func ncRequestBody(_ r: URLRequest) -> Data?\n"
    "@_silgen_name(\"nc_request_set_bearer\") func ncRequestSetBearer(_ r: inout URLRequest, _ token: String)\n"
    "@_silgen_name(\"nc_response_status\") func ncResponseStatus(_ r: HTTPURLResponse) -> Int\n"
    "@_silgen_name(\"nc_response_is_2xx\") func ncResponseIs2xx(_ r: HTTPURLResponse) -> Bool\n"
    "@_silgen_name(\"nc_response_is_4xx\") func ncResponseIs4xx(_ r: HTTPURLResponse) -> Bool\n"
    "@_silgen_name(\"nc_response_is_5xx\") func ncResponseIs5xx(_ r: HTTPURLResponse) -> Bool\n"
    "@_silgen_name(\"nc_response_header\") func ncResponseHeader(_ r: HTTPURLResponse, _ field: String) -> String?\n"
    "@_silgen_name(\"nc_response_mime\") func ncResponseMime(_ r: HTTPURLResponse) -> String?\n"
    "@_silgen_name(\"nc_response_length\") func ncResponseLength(_ r: HTTPURLResponse) -> Int64\n";

static const char http_checks[] =
    "\n"
    "func testHttp() {\n"
    "    let url = URL(string: \"test:/unit?value=%CE%BB\")!\n"
    "    var r = ncRequestCreate(url)\n"
    "    var ref = URLRequest(url: url)\n"
    "    let original = r\n"
    "    precondition(ncRequestUrl(r) == url && ncRequestBody(r) == nil)\n"
    "    precondition(ncRequestMethod(r) == ref.httpMethod)\n"
    "    precondition(ncRequestTimeout(r) == ref.timeoutInterval)\n"
    "    precondition(ncRequestPolicy(r) == ref.cachePolicy)\n"
    "    for method: String? in [\"post\", \"PATCH\", String(repeating: \"X\", count: 32), nil] {\n"
    "        ncRequestSetMethod(&r, method)\n"
    "        ref.httpMethod = method\n"
    "        precondition(ncRequestMethod(r) == ref.httpMethod && r.httpMethod == ref.httpMethod)\n"
    "    }\n"
    "    ncRequestSetTimeout(&r, 12.125)\n"
    "    ncRequestSetPolicy(&r, .returnCacheDataElseLoad)\n"
    "    precondition(ncRequestTimeout(r) == 12.125 && r.timeoutInterval == 12.125)\n"
    "    precondition(ncRequestPolicy(r) == .returnCacheDataElseLoad)\n"
    "    precondition(ncRequestHeader(r, \"X-Field\") == nil)\n"
    "    ncRequestSetHeader(&r, \"X-Field\", \"one\")\n"
    "    ref.setValue(\"one\", forHTTPHeaderField: \"X-Field\")\n"
    "    let snapshot = r\n"
    "    let long = String(repeating: \"sample\", count: 64)\n"
    "    ncRequestAddHeader(&r, \"x-fieLD\", long)\n"
    "    ref.addValue(long, forHTTPHeaderField: \"x-fieLD\")\n"
    "    precondition(ncRequestHeader(r, \"X-FIELD\") == ref.value(forHTTPHeaderField: \"x-field\"))\n"
    "    ncRequestSetHeader(&r, \"x-field\", nil)\n"
    "    precondition(ncRequestHeader(r, \"X-Field\") == nil && ncRequestHeader(snapshot, \"x-field\") == \"one\")\n"
    "    for token in [\"x\", long] {\n"
    "        ncRequestSetBearer(&r, token)\n"
    "        precondition(ncRequestHeader(r, \"authorization\") == \"Bearer \" + token)\n"
    "    }\n"
    "\n"
    "    var bytes = Data((0..<8192).map { UInt8(truncatingIfNeeded: $0) })\n"
    "    for body: Data? in [Data(), Data([1, 0, 255]), bytes[37..<8191], bytes, nil] {\n"
    "        ncRequestSetBody(&r, body)\n"
    "        precondition(ncRequestBody(r) == body && r.httpBody == body)\n"
    "    }\n"
    "    ncRequestSetBody(&r, bytes)\n"
    "    bytes[0] = 255\n"
    "    let copied = r\n"
    "    ncRequestSetBody(&r, nil)\n"
    "    precondition(ncRequestBody(copied)?.first == 0 && ncRequestBody(r) == nil)\n"
    "    precondition(original == URLRequest(url: url) && original.allHTTPHeaderFields == nil)\n"
    "    precondition(original.timeoutInterval == ref.timeoutInterval && original.httpBody == nil)\n"
    "\n"
    "    for status in [100, 199, 200, 204, 299, 300, 399, 400, 499, 500, 599, 600] {\n"
    "        let headers = [\"X-Test\": long, \"Content-Type\": \"text/plain; charset=utf-8\",\n"
    "                       \"Content-Length\": \"12884901888\"]\n"
    "        let h = HTTPURLResponse(url: url, statusCode: status, httpVersion: \"HTTP/1.1\",\n"
    "                                headerFields: status == 100 ? nil : headers)!\n"
    "        precondition(ncResponseStatus(h) == h.statusCode)\n"
    "        precondition(ncResponseIs2xx(h) == (200..<300).contains(status))\n"
    "        precondition(ncResponseIs4xx(h) == (400..<500).contains(status))\n"
    "        precondition(ncResponseIs5xx(h) == (500..<600).contains(status))\n"
    "        precondition(ncResponseHeader(h, \"x-TEst\") == (status == 100 ? nil : long))\n"
    "        precondition(ncResponseHeader(h, \"X-Missing\") == nil)\n"
    "        precondition(ncResponseMime(h) == h.mimeType && ncResponseLength(h) == h.expectedContentLength)\n"
    "    }\n"
    "}\n";

/* Cache tests. */
static const char cache_tests[] =
    "typealias StringCache = NSCache<NSString, AnyObject>\n"
    "@_silgen_name(\"nc_cache_create\") func makeCache() -> StringCache\n"
    "@_silgen_name(\"nc_cache_get\") func cacheGet(_ cache: StringCache, _ key: NSString) -> AnyObject?\n"
    "@_silgen_name(\"nc_cache_set\") func cacheSet(_ cache: StringCache, _ key: NSString, _ value: AnyObject)\n"
    "@_silgen_name(\"nc_cache_set_cost\") func cachePut(_ cache: StringCache, _ key: NSString, _ value: AnyObject, _ cost: Int)\n"
    "@_silgen_name(\"nc_cache_remove\") func cacheRemove(_ cache: StringCache, _ key: NSString)\n"
    "@_silgen_name(\"nc_cache_clear\") func cacheClear(_ cache: StringCache)\n"
    "@_silgen_name(\"nc_cache_set_limit\") func cacheLimit(_ cache: StringCache, _ n: Int)\n"
    "@_silgen_name(\"nc_cache_set_cost_limit\") func cacheCost(_ cache: StringCache, _ n: Int)\n"
    "\n"
    "typealias StringLRU = NSObject\n"
    "@_silgen_name(\"nc_lru_create\") func makeLRU(_ capacity: Int) -> StringLRU\n"
    "@_silgen_name(\"nc_lru_get_int\") func getInt(_ c: StringLRU, _ key: String) -> Int?\n"
    "@_silgen_name(\"nc_lru_set_int\") func putInt(_ c: StringLRU, _ key: String, _ value: Int)\n"
    "@_silgen_name(\"nc_lru_get_string\") func getText(_ c: StringLRU, _ key: String) -> String?\n"
    "@_silgen_name(\"nc_lru_set_string\") func putText(_ c: StringLRU, _ key: String, _ value: String)\n"
    "@_silgen_name(\"nc_lru_remove\") func removeLRU(_ c: StringLRU, _ key: String)\n"
    "@_silgen_name(\"nc_lru_clear\") func clearLRU(_ c: StringLRU)\n"
    "@_silgen_name(\"nc_lru_count\") func countLRU(_ c: StringLRU) -> Int\n"
    "\n"
    "func testCache() {\n"
    "    let c = makeCache()\n"
    "    cacheLimit(c,8)\n"
    "    cacheCost(c,2048)\n"
    "    precondition(c.countLimit == 8 && c.totalCostLimit == 2048)\n"
    "    let key: NSString = \"cache\"\n"
    "    weak var weakValue: NSObject?\n"
    "    autoreleasepool {\n"
    "        let a = NSObject(), b = NSObject()\n"
    "        weakValue = b\n"
    "        precondition(cacheGet(c,key) == nil)\n"
    "        cacheSet(c,key,a)\n"
    "        precondition(c.object(forKey:key) === a)\n"
    "        cachePut(c,key,b,17)\n"
    "        precondition(cacheGet(c,key) === b)\n"
    "    }\n"
    "    precondition(weakValue != nil)\n"
    "    cacheRemove(c,key)\n"
    "    precondition(cacheGet(c,key) == nil && weakValue == nil)\n"
    "    cacheSet(c,key,NSObject())\n"
    "    cacheClear(c)\n"
    "    precondition(c.object(forKey:key) == nil)\n"
    "    for n in [Int.min, -1, 0] {\n"
    "        let empty = makeLRU(n)\n"
    "        putInt(empty,\"a\",7)\n"
    "        putText(empty,\"b\",\"test\")\n"
    "        precondition(countLRU(empty) == 0 && getInt(empty,\"a\") == nil)\n"
    "    }\n"
    "    let l = makeLRU(2)\n"
    "    let long = String(repeating:\"🦋\",count:64)\n"
    "    putInt(l,\"é\",Int.min)\n"
    "    putText(l,\"\",long)\n"
    "    precondition(getInt(l,\"e\\u{301}\") == Int.min)\n"
    "    putInt(l,\"a\",Int.max)\n"
    "    precondition(getText(l,\"\") == nil)\n"
    "    precondition(getText(l,\"é\") == nil)\n"
    "    putText(l,\"b\",long)\n"
    "    precondition(getInt(l,\"é\") == nil && getInt(l,\"a\") == Int.max)\n"
    "    putText(l,\"a\",\"\")\n"
    "    precondition(getInt(l,\"a\") == nil && getText(l,\"a\") == \"\")\n"
    "    let saved = getText(l,\"b\")\n"
    "    removeLRU(l,\"b\")\n"
    "    removeLRU(l,\"b\")\n"
    "    precondition(countLRU(l) == 1)\n"
    "    clearLRU(l)\n"
    "    precondition(saved == long && countLRU(l) == 0)\n"
    "    let unownedToken = NSObject()\n"
    "    putInt(unownedToken,\"bad\",1)\n"
    "    precondition(countLRU(unownedToken) == 0 && getInt(unownedToken,\"bad\") == nil)\n"
    "    let unlimited = makeLRU(Int.max)\n"
    "    putInt(unlimited,\"a\",1)\n"
    "    putText(unlimited,\"b\",\"b\")\n"
    "    precondition(countLRU(unlimited) == 2)\n"
    "    verifyLRU()\n"
    "}\n";

static const char lru_tests[] =
    "private func verifyLRU() {\n"
    "    enum Value: Equatable { case int(Int), text(String) }\n"
    "    var seed: UInt64 = 42\n"
    "    func pick(_ n: Int) -> Int {\n"
    "        seed = seed &* 6364136223846793005 &+ 1\n"
    "        return Int(seed >> 31) % n\n"
    "    }\n"
    "    let keys = [\"é\", \"e\\u{301}\", \"\", \"a\\0b\", \"A\", \"a\", \"🦋\", \"ß\",\n"
    "                \"123\", \"漢字\", \"x\", String(repeating:\"🍜\",count:80)]\n"
    "    for capacity in [1, 2, 5, 32] {\n"
    "        let l = makeLRU(capacity)\n"
    "        var order = [String](), values = [String: Value]()\n"
    "        func touch(_ k: String) {\n"
    "            order.removeAll { $0 == k }\n"
    "            order.append(k)\n"
    "            if order.count > capacity { values.removeValue(forKey: order.removeFirst()) }\n"
    "        }\n"
    "        for i in 0..<1024 {\n"
    "            let k = keys[pick(keys.count)]\n"
    "            switch pick(17) {\n"
    "            case 0:\n"
    "                clearLRU(l)\n"
    "                order.removeAll()\n"
    "                values.removeAll()\n"
    "            case 1...2:\n"
    "                removeLRU(l,k)\n"
    "                values.removeValue(forKey: k)\n"
    "                order.removeAll { $0 == k }\n"
    "            case 3...6:\n"
    "                let x = i - 500\n"
    "                putInt(l,k,x)\n"
    "                values[k] = .int(x)\n"
    "                touch(k)\n"
    "            case 7...10:\n"
    "                let x = k + String(i)\n"
    "                putText(l,k,x)\n"
    "                values[k] = .text(x)\n"
    "                touch(k)\n"
    "            case 11...13:\n"
    "                let x = getInt(l,k)\n"
    "                if case let .int(v) = values[k] { precondition(x == v); touch(k) }\n"
    "                else { precondition(x == nil) }\n"
    "            default:\n"
    "                let s = getText(l,k)\n"
    "                if case let .text(v) = values[k] { precondition(s == v); touch(k) }\n"
    "                else { precondition(s == nil) }\n"
    "            }\n"
    "            precondition(countLRU(l) == values.count)\n"
    "        }\n"
    "    }\n"
    "}\n";

/* Plist tests. */

static const char plist_tests[] =
    "@_silgen_name(\"nc_plist_encoder\") func nc_plist_encoder() -> PropertyListEncoder\n"
    "@_silgen_name(\"nc_plist_decoder\") func nc_plist_decoder() -> PropertyListDecoder\n"
    "@_silgen_name(\"nc_plist_set_format\") func nc_plist_set_format(_ encoder: PropertyListEncoder, _ format: PropertyListSerialization.PropertyListFormat)\n"
    "@_silgen_name(\"nc_plist_encode\") func nc_plist_encode<T: Encodable>(_ encoder: PropertyListEncoder, _ value: T) throws -> Data\n"
    "@_silgen_name(\"nc_plist_decode\") func nc_plist_decode<T: Decodable>(_ decoder: PropertyListDecoder, _ type: T.Type, _ data: Data) throws -> T\n"
    "@_silgen_name(\"nc_query_read\") func nc_query_read(_ service: String, _ account: String) -> CFDictionary\n"
    "@_silgen_name(\"nc_query_add\") func nc_query_add(_ service: String, _ account: String, _ value: Data) -> CFDictionary\n"
    "@_silgen_name(\"nc_query_update\") func nc_query_update(_ service: String, _ account: String, _ value: Data) -> (CFDictionary, CFDictionary)\n"
    "@_silgen_name(\"nc_query_delete\") func nc_query_delete(_ service: String, _ account: String) -> CFDictionary\n"
    "private struct PlistRecord: Codable, Equatable {\n"
    "    var title: String\n"
    "    var date: Date\n"
    "    var bytes: Data\n"
    "    var fields: [String: [Int]]\n"
    "}\n"
    "private struct PlistFailure: Encodable {\n"
    "    func encode(to encoder: Encoder) throws {\n"
    "        throw EncodingError.invalidValue(1, .init(codingPath: [], debugDescription: \"invalid\"))\n"
    "    }\n"
    "}\n"
    "func testPlist() throws {\n"
    "    let e = nc_plist_encoder(), d = nc_plist_decoder()\n"
    "    let input = PlistRecord(title: \"α中&<>\", date: Date(timeIntervalSince1970: -1),\n"
    "                            bytes: Data(0...255), fields: [\"test\": [1, -3, 7]])\n"
    "    do { _ = try nc_plist_encode(e, PlistFailure()); preconditionFailure() }\n"
    "    catch EncodingError.invalidValue { }\n"
    "    do { _ = try nc_plist_decode(d, PlistRecord.self, Data([255])); preconditionFailure() }\n"
    "    catch is DecodingError { }\n"
    "    for format: PropertyListSerialization.PropertyListFormat in [.binary, .xml] {\n"
    "        nc_plist_set_format(e, format)\n"
    "        precondition(e.outputFormat == format)\n"
    "        let encoded = try nc_plist_encode(e, input)\n"
    "        precondition(encoded.starts(with: (format == .binary ? \"bplist\" : \"<?xml\").utf8))\n"
    "        let decoded = try PropertyListDecoder().decode(PlistRecord.self, from: encoded)\n"
    "        let native = PropertyListEncoder()\n"
    "        native.outputFormat = format\n"
    "        let value = try nc_plist_decode(d, PlistRecord.self, native.encode(input))\n"
    "        precondition(value == input && decoded == input)\n"
    "    }\n"
    "    for bytes in [Data(), Data([0, 255]), input.bytes] {\n"
    "        let service = \"synthetic.service.π\", account = \"fixture.中\"\n"
    "        let (read, add, update, remove) = autoreleasepool {\n"
    "            (nc_query_read(service, account), nc_query_add(service, account, bytes),\n"
    "             nc_query_update(service, account, bytes), nc_query_delete(service, account))\n"
    "        }\n"
    "        let base: [String: Any] = [kSecClass as String: kSecClassGenericPassword,\n"
    "            kSecAttrService as String: service, kSecAttrAccount as String: account]\n"
    "        let changed = [kSecValueData as String: bytes]\n"
    "        var expected = base\n"
    "        expected[kSecMatchLimit as String] = kSecMatchLimitOne\n"
    "        expected[kSecReturnData as String] = true\n"
    "        precondition(CFEqual(read, expected as CFDictionary))\n"
    "        expected = base\n"
    "        expected[kSecValueData as String] = bytes\n"
    "        precondition(CFEqual(add, expected as CFDictionary))\n"
    "        precondition(CFEqual(remove, base as CFDictionary))\n"
    "        precondition(CFEqual(update.0, remove) && CFEqual(update.1, changed as CFDictionary))\n"
    "    }\n"
    "}\n";

/* Retry tests. */
static const char retry_declarations[] =
    "@_silgen_name(\"nc_error_code\") func rawError(_ error: URLError) -> Int\n"
    "@_silgen_name(\"nc_error_is_cancelled\") func isCancelled(_ error: URLError) -> Bool\n"
    "@_silgen_name(\"nc_error_is_timeout\") func isTimeout(_ error: URLError) -> Bool\n"
    "@_silgen_name(\"nc_error_is_offline\") func isOffline(_ error: URLError) -> Bool\n"
    "@_silgen_name(\"nc_error_is_transport\") func isTransport(_ error: URLError) -> Bool\n"
    "@_silgen_name(\"nc_error_is_retryable\") func retryableError(_ error: URLError) -> Bool\n"
    "@_silgen_name(\"nc_status_is_retryable\") func retryableStatus(_ status: Int) -> Bool\n"
    "@_silgen_name(\"nc_retry_delay\")\n"
    "func retryDelay(_ attempt: Int, _ base: Double, _ cap: Double,\n"
    "                _ jitter: Double, _ sample: Double) -> Double\n";

static const char retry_tests[] =
    "func testRetry() {\n"
    "    let offline: [URLError.Code] = [\n"
    "        .notConnectedToInternet, .internationalRoamingOff, .callIsActive, .dataNotAllowed\n"
    "    ]\n"
    "    let transient: [URLError.Code] = [\n"
    "        .backgroundSessionWasDisconnected, .timedOut, .cannotFindHost, .cannotConnectToHost,\n"
    "        .networkConnectionLost, .dnsLookupFailed, .notConnectedToInternet\n"
    "    ]\n"
    "    let transport = offline + transient + [\n"
    "        .secureConnectionFailed, .serverCertificateHasBadDate, .serverCertificateUntrusted,\n"
    "        .serverCertificateHasUnknownRoot, .serverCertificateNotYetValid,\n"
    "        .clientCertificateRejected, .clientCertificateRequired\n"
    "    ]\n"
    "    for n in Array(-2100...12) + [Int.min, Int.max, (1 << 32) - 1001] {\n"
    "        let code = URLError.Code(rawValue: n)\n"
    "        let e = URLError(code)\n"
    "        precondition(rawError(e) == e.code.rawValue)\n"
    "        precondition(isCancelled(e) == (code == .cancelled))\n"
    "        precondition(isTimeout(e) == (code == .timedOut))\n"
    "        precondition(isOffline(e) == offline.contains(code))\n"
    "        precondition(isTransport(e) == transport.contains(code))\n"
    "        precondition(retryableError(e) == transient.contains(code))\n"
    "    }\n"
    "    for n in Array(-1...999) + [Int.min,Int.max,(1 << 32) + 429] {\n"
    "        precondition(retryableStatus(n) == [408,425,429,500,502,503,504].contains(n))\n"
    "    }\n"
    "    precondition(retryDelay(0,0.5,24,0.25,0) == 0.375)\n"
    "    precondition(retryDelay(2,0.5,24,0.25,1) == 2.5)\n"
    "    precondition(retryDelay(20,0.5,24,0.25,1) == 24)\n"
    "    let intervals: [Double] = [\n"
    "        .nan, -.infinity, -1, -0.0, 0, .leastNonzeroMagnitude, .leastNormalMagnitude,\n"
    "        0.1, 0.75, 2, 23, .greatestFiniteMagnitude, .infinity\n"
    "    ]\n"
    "    let unit: [Double] = [-1,0,0.1,0.5,1,2,.infinity,.nan]\n"
    "    func clamp(_ x: Double) -> Double { x > 0 ? min(1,x) : 0 }\n"
    "    for a in [Int.min,-1,0,1,6,63,1024,2097,2098,Int.max] {\n"
    "        for base in intervals {\n"
    "            for cap in intervals {\n"
    "                let valid = base.isFinite && base > 0 && cap.isFinite && cap > 0\n"
    "                let scaled = valid ? min(scalbn(base,Int32(min(4096,max(0,a)))),cap) : 0\n"
    "                for fraction in unit {\n"
    "                    for sample in unit {\n"
    "                        let factor = 1 + clamp(fraction) * (2 * clamp(sample) - 1)\n"
    "                        let expect = valid ? min(scaled * factor,cap) : 0\n"
    "                        let result = retryDelay(a,base,cap,fraction,sample)\n"
    "                        precondition(result.isFinite && result.bitPattern == expect.bitPattern)\n"
    "                    }\n"
    "                }\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "}\n";

static const char workflow_tests[] =
    "private struct TestPost: Codable, Equatable {\n"
    "    let title: String\n"
    "    let itemIDs: [Int]\n"
    "}\n"
    "func testWorkflow() throws {\n"
    "    let url = URL(string: \"test:/submit\")!\n"
    "    var request = ncRequestCreate(url)\n"
    "    let original = TestPost(title: \"sample-🌒\", itemIDs: [1, -2, 3])\n"
    "    let encoder = nc_plist_encoder()\n"
    "    nc_plist_set_format(encoder,.binary)\n"
    "    let data = try nc_plist_encode(encoder,original)\n"
    "    ncRequestSetMethod(&request, \"POST\")\n"
    "    ncRequestSetHeader(&request, \"Content-Type\", \"application/x-plist\")\n"
    "    ncRequestSetTimeout(&request, 18)\n"
    "    ncRequestSetBody(&request, data)\n"
    "    let snapshot = request\n"
    "    ncRequestSetBody(&request, nil)\n"
    "    let decoded = try nc_plist_decode(nc_plist_decoder(),TestPost.self,ncRequestBody(snapshot)!)\n"
    "    precondition(decoded == original && ncRequestBody(request) == nil)\n"
    "    let response = HTTPURLResponse(url: url, statusCode: 429, httpVersion: nil,\n"
    "                                   headerFields: [\"Retry-After\": \"15\"])!\n"
    "    precondition(ncResponseIs4xx(response) && retryableStatus(ncResponseStatus(response)))\n"
    "    let wait = Double(ncResponseHeader(response,\"retry-after\")!)!\n"
    "    precondition(max(retryDelay(2,1,30,0.25,1),wait) == 15)\n"
    "}\n"
    "private final class SharedLRU: @unchecked Sendable {\n"
    "    let token = makeLRU(64)\n"
    "}\n"
    "func testConcurrentCache() {\n"
    "    let store = SharedLRU()\n"
    "    DispatchQueue.concurrentPerform(iterations: 64) { i in\n"
    "        autoreleasepool {\n"
    "            let key = \"key-\" + String(i)\n"
    "            for j in 0..<16 {\n"
    "                putInt(store.token,key,j)\n"
    "                precondition(getInt(store.token,key) == j)\n"
    "                putText(store.token,key,key)\n"
    "                precondition(getText(store.token,key) == key)\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    precondition(countLRU(store.token) == 64)\n"
    "    DispatchQueue.concurrentPerform(iterations: 64) { i in\n"
    "        autoreleasepool { removeLRU(store.token,\"key-\" + String(i)) }\n"
    "    }\n"
    "    precondition(countLRU(store.token) == 0)\n"
    "}\n";

/* Driver. */
static void test_individual(void) {
    for (int i = 0; i < NC_COUNT; ++i) {
        MeBuilder obj;
        me_init(&obj);
        int text = me_sec(&obj, "__TEXT", "__text", 2, S_REGULAR | S_ATTR_PURE_INSTRUCTIONS);
        me_emit_u8(&obj, text, 0);
        assert(nc_emit(&obj, text, "_one", (NcOp)i));
        int idx = me_find_sym(&obj, "_one");
        assert(idx >= 0 && obj.syms[idx].sec_off == 4);
        size_t end = obj.secs[text].len;
        assert(end > 4 && !(end & 3));
        assert(!nc_emit(&obj, text, "_one", (NcOp)i));
        assert(obj.secs[text].len == end && me_ok(&obj));
        assert(nc_emit(&obj, text, "_two", (NcOp)i));
        assert(me_ok(&obj) && obj.secs[text].len > end);
        assert(me_find_sym(&obj, "_SecItemCopyMatching") < 0);
        assert(me_find_sym(&obj, "_SecItemAdd") < 0);
        assert(me_find_sym(&obj, "_SecItemUpdate") < 0);
        assert(me_find_sym(&obj, "_SecItemDelete") < 0);
        me_free(&obj);
    }
}

static void test_preflight(void) {
    MeBuilder obj;
    me_init(&obj);
    int text = me_sec(&obj, "__TEXT", "__text", 2, S_REGULAR | S_ATTR_PURE_INSTRUCTIONS);
    me_def_here(&obj, "_nc_retry_delay", text, true, false, false);
    assert(!nc_emit_all(&obj, text, "_nc_"));
    assert(!obj.secs[text].len && obj.nsyms == 1);
    int empty = me_sec(&obj, "__DATA", "__bss", 3, S_ZEROFILL);
    assert(!nc_emit_all(&obj, empty, "_nc_"));
    assert(!nc_emit(&obj, empty, "_nc_request_create", NC_REQUEST_CREATE));
    assert(!obj.secs[empty].len && obj.nsyms == 1);
    me_free(&obj);
}

/* Compile this file with compiler/net_cache_emit.c, then run on arm64.
 * --emit-only leaves the object and Swift client in the build directory. */
int main(int argc, char **argv) {
    test_preflight();
    test_individual();
    bool emit_only = argc == 2 && !strcmp(argv[1], "--emit-only");
    assert(argc == 1 || emit_only);
    char temp[] = "net_cache.XXXXXX";
    if (!emit_only) assert(mkdtemp(temp) && chdir(temp) == 0);
    MeBuilder obj;
    me_init(&obj);
    obj.subsections_via_symbols = true;
    int text = me_sec(&obj, "__TEXT", "__text", 2,
                      S_REGULAR | S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS);
    assert(!nc_emit(NULL, text, "_bad", NC_REQUEST_CREATE));
    assert(!nc_emit(&obj, -1, "_bad", NC_REQUEST_CREATE));
    assert(!nc_emit(&obj, text, "_bad", NC_COUNT));
    assert(!nc_emit(&obj, text, "", NC_REQUEST_CREATE));
    assert(!nc_name((NcOp)-1) && !nc_name(NC_COUNT));
    assert(!obj.secs[text].len && !obj.nsyms);
    me_undef(&obj, "_nc_request_create");
    assert(nc_emit_all(&obj, text, "_nc_"));
    size_t size = obj.secs[text].len;
    assert(size && !nc_emit_all(&obj, text, "_nc_"));
    assert(!nc_emit(&obj, text, "_nc_request_create", NC_REQUEST_CREATE));
    assert(obj.secs[text].len == size);
    for (int op = 0; op < NC_COUNT; ++op) {
        char name[128];
        int n = snprintf(name, sizeof(name), "_nc_%s", nc_name((NcOp)op));
        assert(n > 0 && (size_t)n < sizeof(name));
        int idx = me_find_sym(&obj, name);
        assert(idx >= 0 && obj.syms[idx].is_ext && obj.syms[idx].sec_idx == text);
        assert(obj.syms[idx].sec_off < size && !(obj.syms[idx].sec_off & 3));
    }
    assert(me_write_obj(&obj, "Helpers.o", 0x000e0000, 0x001b0000));
    me_free(&obj);
    FILE *f = fopen("Client.swift", "w");
    assert(f && fputs("import Foundation\nimport Security\nimport Dispatch\n", f) >= 0);
    const char *parts[] = {
        http_tests, http_checks, cache_tests, lru_tests,
        plist_tests, retry_declarations, retry_tests, workflow_tests
    };
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); ++i) {
        assert(fputs(parts[i], f) >= 0 && fputc('\n', f) != EOF);
    }
    assert(fputs("@main struct Client {\n"
                 "    static func main() throws {\n"
                 "        try autoreleasepool {\n"
                 "            testHttp()\n"
                 "            testCache()\n"
                 "            testConcurrentCache()\n"
                 "            try testPlist()\n"
                 "            testRetry()\n"
                 "            try testWorkflow()\n"
                 "        }\n"
                 "        print(\"net_cache differential tests passed\")\n"
                 "    }\n"
                 "}\n", f) >= 0 && fclose(f) == 0);
    printf("emitted %d native helpers (%zu bytes)\n", NC_COUNT, size);
    if (emit_only) return 0;
    assert(system("timeout 5 swiftc -parse-as-library -swift-version 6 -warnings-as-errors "
                  "Client.swift Helpers.o -o client") == 0);
    assert(system("timeout 5 ./client") == 0);
    assert(!remove("Helpers.o") && !remove("Client.swift") && !remove("client"));
    assert(!chdir("..") && !rmdir(temp));
    return 0;
}
