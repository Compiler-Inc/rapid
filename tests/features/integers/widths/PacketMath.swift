func signedSum(_ packet: Packet) -> Int {
    return Int(packet.a) + Int(packet.c) + Int(packet.h)
}

func unsignedSum(_ packet: Packet) -> UInt64 {
    return UInt64(packet.b) + UInt64(packet.e) + UInt64(packet.g)
}

func compare(_ left: Packet, _ right: Packet) -> [Bool] {
    return [
        left.a < right.a, left.b < right.b, left.c < right.c, left.d < right.d,
        left.e < right.e, left.f < right.f, left.g < right.g, left.h < right.h,
    ]
}

func average(_ x: Int8, _ y: Int8, _ z: UInt8, _ w: Int16) -> Int16 {
    return (Int16(x) + Int16(y) + Int16(z) + w) / 4
}
