func two<A, B>(_ a: A, _ b: B) -> String { "\(a)|\(b)" }
public func pairs<each A, each B>(_ a: repeat each A, b: repeat each B) -> (repeat (each A, each B)) { (repeat (each a, each b)) }
public struct Holder<each T> { let v: (repeat each T); public init(_ v: repeat each T) { self.v = (repeat each v) }
    public func nested<each U>(_ u: repeat each U) -> [String] { var r: [String] = []; repeat r.append(two(each v, "\((repeat each u))")); return r } }
public func apart<each A, each B>(_ a: repeat each A, b: repeat each B) -> [String] { var r: [String] = []; repeat r.append(String(describing: each a)); repeat r.append(String(describing: each b)); return r }
