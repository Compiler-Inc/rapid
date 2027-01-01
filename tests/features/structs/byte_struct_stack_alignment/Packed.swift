struct PackedBytes {
    var b0: UInt8 = 1
    var b1: UInt8 = 2
    var b2: UInt8 = 3
    var b3: UInt8 = 4
    var b4: UInt8 = 5
    var b5: UInt8 = 6
    var b6: UInt8 = 7
    var b7: UInt8 = 8
    var b8: UInt8 = 9
    var b9: UInt8 = 10
    var b10: UInt8 = 11
    var b11: UInt8 = 12
    var b12: UInt8 = 13
    var b13: UInt8 = 14
    var b14: UInt8 = 15
}

func readFirstUInt64<T>(_ value: T) -> UInt64 {
    withUnsafeBytes(of: value) { buffer in
        UInt64(littleEndian: buffer.load(as: UInt64.self))
    }
}

func checkPackedAlignment() -> (Bool, Bool) {
    let pad: UInt8 = 0x55
    let packed = PackedBytes()
    let v = readFirstUInt64(packed)
    return (pad == 0x55, v == 0x0807060504030201)
}
