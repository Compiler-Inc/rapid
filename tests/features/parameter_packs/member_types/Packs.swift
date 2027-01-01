func two<A, B>(_ a: A, _ b: B) -> String { "\(a)|\(b)" }
public protocol Shape { associatedtype Unit; var unit: Unit { get } }
extension Int: Shape { public var unit: String { "i\(self)" } }
extension String: Shape { public var unit: Int { count } }
public func units<each A: Shape, each B>(_ a: repeat each A, b: repeat each B, as: repeat ((each A).Unit, each B).Type) -> [String] { var r: [String] = []; repeat r.append(two((each a).unit, each b)); return r }
public func unit<each A: Shape>(_ a: repeat each A) -> (repeat (each A).Unit) { (repeat (each a).unit) }
