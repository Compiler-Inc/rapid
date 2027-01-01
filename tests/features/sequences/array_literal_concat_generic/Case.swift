struct ByteBuffer {
    let bytes: [UInt8]
    init<S: Sequence>(_ elements: S) where S.Element == UInt8 {
        self.bytes = Array(elements)
    }
}

func run() {
    let a = ByteBuffer([0, 0, 0, 1] + [0, 2] + [3] + [4, 5])
    let b = ByteBuffer([9, 8] + [7])
    print(a.bytes.count)
    print(a.bytes.reduce(0) { $0 + Int($1) })
    print(b.bytes.count)
    print(b.bytes[0])
}
