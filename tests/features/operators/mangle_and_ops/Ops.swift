public func mangledNameIsPresent<T>(_ type: T.Type) -> Bool {
    return _mangledTypeName(type) != nil
}

public func mangledIntName() -> String {
    return _mangledTypeName(Int.self) ?? "none"
}

public protocol EquatableBox {
    associatedtype Element: Equatable
    var current: Element? { get }
}

extension EquatableBox {
    public func differs(_ value: Element) -> Bool {
        return current != value
    }

    public func differsReversed(_ value: Element) -> Bool {
        return value != current
    }
}

extension Collection where Element: Equatable {
    public func firstDiffers(_ value: Element) -> Bool {
        return first != value
    }

    public func pairDiffers(_ a: Element?, _ b: Element) -> Bool {
        return a != b
    }
}

public struct NumBox: EquatableBox {
    public var current: Int?
    public init(_ current: Int?) { self.current = current }
}

public func appendBytesUnconstrained(_ slice: ArraySlice<UInt8>) -> [UInt8] {
    return Array(slice + [4, 5])
}

public func appendBytesViaLet(_ slice: ArraySlice<UInt8>) -> [UInt8] {
    let joined = slice + [6, 7]
    return Array(joined)
}

public func prependBytesUnconstrained(_ slice: ArraySlice<UInt8>) -> [UInt8] {
    return Array([1, 2] + slice)
}

public func == <T: CustomStringConvertible, U: CustomStringConvertible>(lhs: T, rhs: U) -> Bool {
    return lhs.description == rhs.description
}

public func equalDescriptions(_ a: CustomStringConvertible, _ b: CustomStringConvertible) -> Bool {
    return a == b
}
