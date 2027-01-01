struct Buf {
    var total: Int = 0
}

final class Writer {
    var buf: Buf!
    func append(_ b: inout Buf, _ x: Int) {
        b.total += x
    }
    func run() -> Int {
        buf = Buf(total: 10)
        append(&self.buf, 5)
        append(&buf, 7)
        return buf.total
    }
}

print(Writer().run())
