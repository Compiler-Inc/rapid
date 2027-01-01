@_exported import struct DepKit.SharedInfo

public struct Op {
    public var name: String
    public init(_ name: String) { self.name = name }
}

public func describe(_ op: Op) -> String {
    op.name
}
