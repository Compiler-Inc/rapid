@inline(never) func id<T>(_ x: T) -> T { x }

let v64: Int64 = id(Int64(bitPattern: 0x8123456789ABCDEF))
let u64: UInt64 = id(0x8123456789ABCDEF)
let u32: UInt32 = id(0xF0000001)
let s8: Int8 = id(-64)

// Wrapping shifts >= bitWidth and negative
var shifts = [0, 1, 7, 8, 31, 32, 63, 64, 65, -1, -63, -64, -65]
var accL: UInt64 = 0
var accR: UInt64 = 0
var accS: Int64 = 0
for sh in shifts {
    accL ^= (u64 &<< sh)
    accR ^= (u64 &>> sh)
    accS ^= (v64 &>> sh)
}
print("wrap:\(accL),\(accR),\(UInt64(bitPattern: accS))")

// Smart shifts >= bitWidth and negative
var smartU: UInt64 = 0
var smartS: Int64 = 0
for sh in [0, 1, 63, 64, 100, -1, -64, -100] {
    smartU = smartU &* 31 &+ (u64 >> sh)
    smartU = smartU &* 31 &+ (u64 << sh)
    smartS = smartS &* 31 &+ (v64 >> sh)
    smartS = smartS &* 31 &+ (v64 << sh)
}
print("smart:\(smartU),\(UInt64(bitPattern: smartS))")

// Narrow shifts
print("s8sh:\(s8 &>> 1),\(s8 &>> 8),\(s8 >> 8),\(s8 << 8)")
print("u32sh:\(u32 &<< 32),\(u32 &>> 33),\(u32 << 32),\(u32 >> 32)")

// Bit counts and byte swap
let samples: [UInt64] = [0, 1, 0x8000000000000000, 0x000000000000F000, 0x0123456789ABCDEF, UInt64.max]
for x in samples {
    print("bc:\(x.leadingZeroBitCount),\(x.trailingZeroBitCount),\(x.nonzeroBitCount),\(x.byteSwapped)")
}
let u32s: [UInt32] = [0, 1, 0x12345678, 0xFF00AA55]
for x in u32s {
    print("bc32:\(x.leadingZeroBitCount),\(x.trailingZeroBitCount),\(x.nonzeroBitCount),\(x.byteSwapped)")
}
