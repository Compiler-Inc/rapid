import Darwin

@inline(never)
func makeHeapString(_ unit: String, _ count: Int) -> String? {
    if count <= 0 { return nil }
    return String(repeating: unit, count: count)
}

@inline(never)
func makeBytes(_ byte: UInt8, _ count: Int) -> [UInt8]? {
    if count <= 0 { return nil }
    var out = [UInt8]()
    out.reserveCapacity(count)
    for i in 0..<count {
        out.append(byte &+ UInt8(i & 0x0f))
    }
    return out
}

@inline(never)
func takeOptCString(_ p: UnsafePointer<CChar>?) -> Int {
    guard let p else { return -1 }
    return Int(strlen(p))
}

@inline(never)
func takeOptCStringCmp(_ p: UnsafePointer<CChar>?, _ expected: String) -> Bool {
    guard let p else { return false }
    return expected.withCString { strcmp(p, $0) == 0 }
}

@inline(never)
func takeOptRaw(_ p: UnsafeRawPointer?, _ expectedLen: Int) -> Bool {
    guard let p else { return expectedLen < 0 }
    let bytes = p.assumingMemoryBound(to: UInt8.self)
    return bytes[0] == UInt8(ascii: "A") && bytes[expectedLen - 1] == UInt8(ascii: "A")
}

@inline(never)
func takeOptBytes(_ p: UnsafePointer<UInt8>?, _ expected: [UInt8]) -> Bool {
    guard let p else { return expected.isEmpty }
    return expected.withUnsafeBufferPointer { buf in
        memcmp(p, buf.baseAddress!, buf.count) == 0
    }
}

@inline(never)
func takeOptBytesRaw(_ p: UnsafeRawPointer?, _ expected: [UInt8]) -> Bool {
    guard let p else { return expected.isEmpty }
    return expected.withUnsafeBufferPointer { buf in
        memcmp(p, buf.baseAddress!, buf.count) == 0
    }
}

struct Holder {
    var path: String
}

@inline(never)
func makeHolder(_ path: String?) -> Holder? {
    path.map { Holder(path: $0) }
}

// 1. Non-small heap String? (some and nil) -> C const char * (strlen, strcmp)
let longA = String(repeating: "A", count: 96)
let optSome: String? = makeHeapString("A", 96)
let optNil: String? = makeHeapString("A", 0)
print("str_some_len", takeOptCString(optSome))
print("str_some_cmp", takeOptCStringCmp(optSome, longA))
print("str_nil_len", takeOptCString(optNil))

// Direct C strlen on String? and String? returned as a temporary
if let p = optSome {
    print("str_direct", p.count == 96)
}
print("str_temp_len", takeOptCString(makeHeapString("B", 128)))
print("str_temp_nil", takeOptCString(makeHeapString("B", 0)))

// 2. String? -> UnsafeRawPointer? (some and nil)
print("str_raw_some", takeOptRaw(optSome, 96))
print("str_raw_nil", takeOptRaw(optNil, -1))

// 3. Optional chaining returning String? -> const char *
let holderSome = makeHolder(makeHeapString("C", 80))
let holderNil = makeHolder(nil)
print("chain_some_len", takeOptCString(holderSome?.path))
print("chain_nil_len", takeOptCString(holderNil?.path))

// 4. [UInt8]? (some and nil) -> const uint8_t * and UnsafeRawPointer?
let expectedBytes = makeBytes(0x41, 64)!
let bytesSome: [UInt8]? = makeBytes(0x41, 64)
let bytesNil: [UInt8]? = makeBytes(0x41, 0)
print("bytes_some", takeOptBytes(bytesSome, expectedBytes))
print("bytes_nil", takeOptBytes(bytesNil, []))
print("bytes_temp", takeOptBytes(makeBytes(0x41, 64), expectedBytes))
print("bytes_raw_some", takeOptBytesRaw(bytesSome, expectedBytes))
print("bytes_raw_nil", takeOptBytesRaw(bytesNil, []))
print("bytes_temp_raw", takeOptBytesRaw(makeBytes(0x41, 64), expectedBytes))
print("done")
