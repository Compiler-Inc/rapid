import Shim

public protocol Adder {
    static var add: (Int, Int) -> Int { get }
}

extension Int: Adder {
    public static let add = shimAdd
}
