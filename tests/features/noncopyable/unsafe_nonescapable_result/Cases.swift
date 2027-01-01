@_unsafeNonescapableResult
@inlinable @inline(__always)
@_lifetime(borrow source)
public func rebindBorrow<T: ~Copyable & ~Escapable, U: ~Copyable & ~Escapable>(
    of value: consuming T,
    to source: borrowing U
) -> T {
    value
}

@_unsafeNonescapableResult
@inlinable @inline(__always)
@_lifetime(copy source)
public func rebindCopy<T: ~Copyable & ~Escapable, U: ~Copyable & ~Escapable>(
    of value: consuming T,
    copyingFrom source: consuming U
) -> T {
    value
}

struct Holder {
    internal var token: Int {
        @_alwaysEmitIntoClient get { 42 }
    }
}

func runAll() {
    let items: [UInt8] = [1, 2, 3]
    let count = items.withUnsafeBytes { raw in
        let span = RawSpan(_unsafeBytes: raw)
        let copy = rebindBorrow(of: span, to: raw)
        return copy.byteCount
    }
    print(count, Holder().token)
}
