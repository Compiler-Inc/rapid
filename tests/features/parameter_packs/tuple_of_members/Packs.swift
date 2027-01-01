func two<A, B>(_ a: A, _ b: B) -> String { "\(a)|\(b)" }
public protocol Shape { associatedtype Unit; var unit: Unit { get } }
extension Int: Shape { public var unit: String { "i\(self)" } }
public func same<each A: Shape>(_ a: repeat each A) -> [String] { let u = (repeat (each a).unit); var r: [String] = []; repeat r.append(two(each a, each u)); return r }
