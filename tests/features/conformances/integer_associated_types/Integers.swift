protocol FromDefaultAlias {
    associatedtype V
    init(_ value: V)
}
extension FromDefaultAlias {
    typealias V = Int
}

protocol SelfAliasInt {
    associatedtype Value
    init(_ value: Value)
}
extension SelfAliasInt where Self: FixedWidthInteger {
    typealias Value = Self
    func cloned() -> Self { Self(self) }
}

protocol ByteReader {
    associatedtype Bytes: Collection
    func withBytes<R>(_ body: (Bytes) -> R) -> R
}
extension ByteReader where Self: FixedWidthInteger {
    func withBytes<R>(_ body: ([UInt8]) -> R) -> R {
        body([UInt8(truncatingIfNeeded: self)])
    }
}

protocol HelperToken {
    var delta: Int { get }
}
struct PlusOne: HelperToken {
    let delta = 1
}

protocol OpaqueRunner {
    associatedtype Out
    func run(_ h: some HelperToken) -> Out
}
extension OpaqueRunner where Self: FixedWidthInteger {
    func run(_ h: some HelperToken) -> Self {
        self &+ Self(truncatingIfNeeded: h.delta)
    }
}

protocol BasisInit {
    associatedtype Basis
    init(from b: Basis)
}
extension BasisInit where Self: FixedWidthInteger {
    init(from b: Int) {
        self = Self(truncatingIfNeeded: b)
    }
    static func fromInt(_ b: Int) -> Self { Self(from: b) }
}

extension Int8: FromDefaultAlias, SelfAliasInt, ByteReader, OpaqueRunner, BasisInit {}
extension UInt8: FromDefaultAlias, SelfAliasInt, ByteReader, OpaqueRunner, BasisInit {}
extension Int16: FromDefaultAlias, SelfAliasInt, ByteReader, OpaqueRunner, BasisInit {}
extension UInt16: FromDefaultAlias, SelfAliasInt, ByteReader, OpaqueRunner, BasisInit {}
extension Int32: FromDefaultAlias, SelfAliasInt, ByteReader, OpaqueRunner, BasisInit {}
extension UInt32: FromDefaultAlias, SelfAliasInt, ByteReader, OpaqueRunner, BasisInit {}
extension Int64: FromDefaultAlias, SelfAliasInt, ByteReader, OpaqueRunner, BasisInit {}
extension UInt64: FromDefaultAlias, SelfAliasInt, ByteReader, OpaqueRunner, BasisInit {}
extension Int: FromDefaultAlias, SelfAliasInt, ByteReader, OpaqueRunner, BasisInit {}
extension UInt: FromDefaultAlias, SelfAliasInt, ByteReader, OpaqueRunner, BasisInit {}

func exercise<T: FromDefaultAlias & SelfAliasInt & ByteReader & OpaqueRunner & BasisInit & FixedWidthInteger>(
    _ type: T.Type, _ n: Int
) -> String where T.Bytes.Element == UInt8, T.Out == T {
    let a = T.fromInt(n)
    let b = a.cloned()
    let firstByte = b.withBytes { $0.first ?? 0 }
    let stepped = b.run(PlusOne())
    return "\(a),\(firstByte),\(stepped)"
}

func runIntegerAssocs() -> String {
    let parts = [
        exercise(Int8.self, 5),
        exercise(UInt8.self, 6),
        exercise(Int16.self, 7),
        exercise(UInt16.self, 8),
        exercise(Int32.self, 9),
        exercise(UInt32.self, 10),
        exercise(Int64.self, 11),
        exercise(UInt64.self, 12),
        exercise(Int.self, 13),
        exercise(UInt.self, 14),
    ]
    return parts.joined(separator: " ")
}
