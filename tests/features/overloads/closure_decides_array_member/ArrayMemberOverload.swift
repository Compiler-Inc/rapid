struct ModeFlags: OptionSet {
    let rawValue: UInt64
    static let first = ModeFlags(rawValue: 1 << 0)
    static let second = ModeFlags(rawValue: 1 << 1)
}

@_disfavoredOverload
func compareValues<T, U>(_ lhs: T, _ op: (T, () -> U) -> Bool, _ rhs: @autoclosure () -> U) -> Bool {
    let value = rhs()
    return op(lhs, { value })
}

@_disfavoredOverload
func compareValues<T>(_ lhs: T, _ op: (T, () -> T) -> Bool, _ rhs: @autoclosure () -> T) -> Bool
where T: BidirectionalCollection, T.Element: Equatable {
    let value = rhs()
    return op(lhs, { value })
}

func checkFlags(_ flags: ModeFlags) -> String {
    let a = compareValues(flags, { $0 == $1() }, [.first])
    let b = compareValues(flags, { $0 == $1() }, [.second])
    return "\(a) \(b)"
}
