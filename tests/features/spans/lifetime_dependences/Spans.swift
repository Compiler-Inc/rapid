@available(macOS 26.0, iOS 26.0, *)
@_lifetime(borrow bytes)
func borrowedSpan(_ bytes: [UInt8]) -> Span<UInt8> {
    bytes.span
}

@available(macOS 26.0, iOS 26.0, *)
@_lifetime(copy span)
func tailSpan(_ span: Span<UInt8>) -> Span<UInt8> {
    let sub = span.extracting(1..<span.count)
    return sub
}

@available(macOS 26.0, iOS 26.0, *)
@_lifetime(immortal)
func emptySpan() -> Span<UInt8> {
    Span()
}

@available(macOS 26.0, iOS 26.0, *)
@_lifetime(borrow first, borrow second)
func chooseSpan(_ pickFirst: Bool, _ first: [UInt8], _ second: [UInt8]) -> Span<UInt8> {
    pickFirst ? first.span : second.span
}

@available(macOS 26.0, iOS 26.0, *)
@_lifetime(dst: copy src)
func replaceSpan(_ dst: inout Span<UInt8>, _ src: Span<UInt8>) {
    dst = src
}

@available(macOS 26.0, iOS 26.0, *)
@_lifetime(borrow ptr)
func makeRaw(_ ptr: UnsafeRawBufferPointer) -> RawSpan {
    RawSpan(_unsafeBytes: ptr)
}

@available(macOS 26.0, iOS 26.0, *)
struct BufferBox {
    var storage: [UInt8]

    @_lifetime(borrow self)
    func view() -> Span<UInt8> {
        storage.span
    }

    var bytes: Span<UInt8> {
        @_lifetime(borrow self)
        get { storage.span }
    }
}

@available(macOS 26.0, iOS 26.0, *)
struct SpanView: ~Escapable {
    let span: Span<UInt8>

    @_lifetime(copy span)
    init(_ span: Span<UInt8>) {
        self.span = span
    }

    @_lifetime(copy self)
    func sliced() -> Span<UInt8> {
        span.extracting(0..<1)
    }
}

@available(macOS 26.0, iOS 26.0, *)
func sumBytes(_ span: borrowing Span<UInt8>) -> Int {
    var total = 0
    for i in span.indices { total += Int(span[i]) }
    return total
}

@available(macOS 26.0, iOS 26.0, *)
func runLifetimes() -> String {
    let a: [UInt8] = [10, 20, 30]
    let b: [UInt8] = [4, 5]
    let s1 = borrowedSpan(a)
    let s2 = tailSpan(s1)
    let s3 = emptySpan()
    let c1 = chooseSpan(true, a, b)
    let c2 = chooseSpan(false, a, b)
    var slot = a.span
    replaceSpan(&slot, b.span)
    let box = BufferBox(storage: [7, 8, 9])
    let view = SpanView(box.view())
    let rawCount = a.withUnsafeBytes { makeRaw($0).byteCount }
    return "\(sumBytes(s1)) \(sumBytes(s2)) \(s3.count) \(sumBytes(c1)) \(sumBytes(c2)) \(sumBytes(slot)) \(sumBytes(box.bytes)) \(sumBytes(view.sliced())) \(rawCount)"
}
