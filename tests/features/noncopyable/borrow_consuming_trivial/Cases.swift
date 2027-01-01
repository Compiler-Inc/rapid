@available(macOS 26.0, iOS 26.0, *)
struct SpanWrap: ~Escapable {
    let view: Span<UInt8>

    @_lifetime(borrow view)
    init(_ view: consuming Span<UInt8>) {
        self.view = view
    }
}

@available(macOS 26.0, iOS 26.0, *)
struct CountView: ~Escapable {
    let count: Int

    @_lifetime(borrow buf)
    init(_ buf: consuming UnsafeBufferPointer<UInt8>) {
        self.count = buf.count
    }

    init(fromInt n: Int) {
        self.count = n
    }

    @_lifetime(borrow raw)
    init(fromRaw raw: consuming UnsafeRawBufferPointer) {
        self.count = raw.count
    }
}

@available(macOS 26.0, iOS 26.0, *)
struct TrivOwner {
    let tag: Int

    @_lifetime(borrow self)
    consuming func emptyView() -> Span<UInt8> {
        Span()
    }
}

@available(macOS 26.0, iOS 26.0, *)
func checkBorrowConsumingTrivial() -> String {
    let a: [UInt8] = [1, 2, 3, 4]
    let c1 = CountView(fromInt: 7).count
    let c2 = a.withUnsafeBufferPointer { CountView($0).count }
    let c3 = a.withUnsafeBytes { CountView(fromRaw: $0).count }
    let sp = a.span
    let c4 = SpanWrap(sp).view.count
    let c5 = TrivOwner(tag: 1).emptyView().count
    return "\(c1) \(c2) \(c3) \(c4) \(c5)"
}
