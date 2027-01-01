func roundTrip<C: Codec>(_ value: C.Value, with codec: C) -> C.Value {
    return codec.unpack(codec.pack(value))
}

func packedText<C: Codec>(_ values: [C.Value], with codec: C) -> String {
    var text = C.label
    for value in values {
        text += " \(codec.pack(value))"
    }
    return text
}

func mirrored(_ point: Point) -> PointCodec.Value {
    let packed: PointCodec.Packed = PointCodec().pack(point)
    return PointCodec().unpack([packed[1], packed[0], packed[2]])
}
