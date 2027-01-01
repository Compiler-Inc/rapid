public protocol Shape { associatedtype Unit; func area() -> Double; var name: String { get set }; func unit() -> Unit }
extension Shape { public func area() -> Double { 1 } }
public func report<S: Shape>(_ s: S) -> String { "\(s.name) \(s.area()) \(s.unit())" }
public protocol Plain { func p() -> Int }
public struct Known: Plain { public init() {}; public func p() -> Int { 3 } }
public func any(_ p: any Plain) -> Int { p.p() }
