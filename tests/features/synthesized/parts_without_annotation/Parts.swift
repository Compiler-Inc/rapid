import Foundation

public enum Phase { case off, on(Int) }
extension Phase: Hashable {}

public struct Allowance: Hashable {
    public var minutes = 15
    public var extra = Double.pi
    public init() {}
}

func newest() -> [Allowance] { [Allowance()] }
