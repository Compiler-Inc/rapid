// UnsafeRawBufferPointer, unaligned loads, withUnsafeBytes, bit rebinding
struct Packed {
    var a: UInt16
    var b: UInt32
    var c: UInt16
}

var buf = [UInt8](repeating: 0, count: 16)
for i in 0..<buf.count { buf[i] = UInt8(i * 17 & 0xff) }

let sum = buf.withUnsafeBytes { raw -> UInt64 in
    var acc: UInt64 = 0
    for off in 0...8 {
        let v = raw.loadUnaligned(fromByteOffset: off, as: UInt32.self)
        acc &+= UInt64(v)
    }
    return acc
}
print("unaligned=\(sum)")

let p = Packed(a: 0x1234, b: 0x89ABCDEF, c: 0x5678)
let bytes = withUnsafeBytes(of: p) { Array($0) }
print("size=\(bytes.count) b0=\(bytes[0]) b1=\(bytes[1])")

var arr: [UInt32] = [0x11223344, 0x55667788]
arr.withUnsafeMutableBytes { raw in
    raw[0] = 0xAA
    raw[5] = 0xBB
}
print("mut=\(String(arr[0], radix: 16)) \(String(arr[1], radix: 16))")
