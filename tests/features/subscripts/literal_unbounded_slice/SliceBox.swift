struct ByteBox {
    let bytes: [UInt8]
    init(bytes: ArraySlice<UInt8>) {
        self.bytes = Array(bytes)
    }
}

func checkSliceLiteral() -> String {
    let b = ByteBox(bytes: [0, 1, 2, 3, 4][...])
    return "\(b.bytes.count) \(b.bytes[0]) \(b.bytes[4])"
}
