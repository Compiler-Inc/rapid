public struct Holder<each T> { let v: (repeat each T); public init(_ v: repeat each T) { self.v = (repeat each v) }
    public func zip<each U>(_ u: repeat (each T, each U)) -> Int { var n = 0; repeat n += MemoryLayout<(each T, each U)>.size; return n } }
