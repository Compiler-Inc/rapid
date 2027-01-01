struct Packet {
    var a: Int8
    var b: UInt32
    var c: Int16
    var d: UInt64
    var e: UInt8
    var f: Int64
    var g: UInt16
    var h: Int32
}

func edges() -> [Packet] {
    return [
        Packet(a: .min, b: .max, c: .min, d: .max, e: .max, f: .min, g: .max, h: .min),
        Packet(a: .max, b: .min, c: .max, d: 1 << 63, e: 128, f: .max, g: 32768, h: .max),
        Packet(a: -1, b: 3_000_000_000, c: -300, d: 5, e: 7, f: -5_000_000_000, g: 9, h: -70_000),
    ]
}
