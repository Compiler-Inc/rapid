@_frozen
public struct Pair {
    public var left: Int
    public var right: Int

    public init(_ left: Int, _ right: Int) {
        self.left = left
        self.right = right
    }

    @_unsafeSelfDependentResult
    public func sum() -> Int {
        left + right
    }
}

@_frozen
public enum Kind {
    case alpha
    case beta(Int)
}

@unsafe
func rawRead(_ p: UnsafePointer<Int>) -> Int {
    unsafe p.pointee
}

func checkLegacyFrozenAndUnsafeHop() -> String {
    let pair = Pair(3, 4)
    let kind: Kind = .beta(5)
    let kindVal: Int
    switch kind {
    case .alpha:
        kindVal = 0
    case .beta(let n):
        kindVal = n
    }

    let values = [10, 20, 30]
    let direct = unsafe pair.left
    let nested = unsafe (unsafe pair.right)
    let subCall = unsafe values[1].advanced(by: 2)
    let fromPtr = values.withUnsafeBufferPointer { buf -> Int in
        let base = unsafe buf.baseAddress.unsafelyUnwrapped
        let first = unsafe base.pointee
        let second = unsafe rawRead(base.advanced(by: 1))
        let count = unsafe buf.count
        return first + second + count
    }

    return "\(pair.sum()) \(kindVal) \(direct) \(nested) \(subCall) \(fromPtr)"
}
