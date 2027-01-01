public struct Wrapped: Equatable {
    public var raw: UInt64
    public init(raw: UInt64) { self.raw = raw }
}

public typealias RawBuf = UnsafeMutablePointer<UInt64>

public extension RawBuf {
    subscript<R: FixedWidthInteger>(_ index: R) -> Wrapped {
        get { Wrapped(raw: self[Int(index)]) }
        nonmutating set { self[Int(index)] = newValue.raw }
    }

    func storeValue<R: FixedWidthInteger>(_ index: R, _ value: Wrapped) {
        self[Int(index)] = value
    }
}
