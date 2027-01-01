public struct Money: Sendable { public var cents: Int; public init(_ c: Int) { cents = c } }
extension DefaultStringInterpolation {
    public mutating func appendInterpolation(_ m: Money) { appendLiteral("$\(m.cents / 100).\(m.cents % 100)") }
    public mutating func appendInterpolation(_ x: Double, digits: Int) { appendInterpolation(Int(x * 100)); appendLiteral("e-\(digits)") }
    public mutating func appendInterpolation<T>(maybe x: T?, or other: String = "none") { if let x { appendInterpolation(x) } else { appendLiteral(other) } }
}
extension String.StringInterpolation { mutating func appendInterpolation(_ a: [Int], joined s: String) { appendLiteral(a.map { "\($0)" }.joined(separator: s)) } }
public func f(_ m: Money, _ o: Int?) -> String { "\(m) \(2.5, digits: 2) \(maybe: o) \(maybe: o, or: "-") \([1, 2], joined: "+")" }
