@available(macOS 10.14.4, *)
struct PacketView: ~Copyable, ~Escapable {
    private let bytes: RawSpan

    @_lifetime(copy bytes)
    init(_ bytes: RawSpan) {
        self.bytes = bytes
    }

    var header: HeaderView? {
        @inline(never)
        @_lifetime(copy self)
        get {
            guard let body = self.findFirst() else {
                return nil
            }
            return HeaderView(body)
        }
    }

    @_lifetime(copy self)
    private func findFirst() -> RawSpan? {
        var rest = self.bytes
        if rest.byteCount >= 2 {
            return rest.extracting(first: 2)
        }
        return nil
    }
}

@available(macOS 10.14.4, *)
struct HeaderView: ~Copyable, ~Escapable {
    private let body: RawSpan

    @_lifetime(copy body)
    init(_ body: RawSpan) {
        self.body = body
    }

    var count: Int { body.byteCount }
}

if #available(macOS 10.14.4, *) {
    let data: [UInt8] = [1, 2, 3, 4]
    let n = data.withUnsafeBytes { raw -> Int in
        let span = RawSpan(_unsafeBytes: raw)
        let pkt = PacketView(span)
        return pkt.header?.count ?? -1
    }
    print(n)
}
