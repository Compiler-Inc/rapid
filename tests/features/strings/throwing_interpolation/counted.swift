enum E: Error { case bad }
public struct T: ExpressibleByStringInterpolation {
    var s: String
    public init(stringLiteral value: String) { s = value }
    public init(stringInterpolation: I) { s = stringInterpolation.s }
    public class I: StringInterpolationProtocol { var s = ""; public typealias StringLiteralType = String
        public required init(literalCapacity: Int, interpolationCount: Int) { s = "\(literalCapacity)/\(interpolationCount):" }
        public func appendLiteral(_ literal: String) { s += literal }
        public func appendInterpolation(_ f: () throws -> Int) rethrows { s += "\(try f())" }
        public func appendInterpolation(check n: Int) throws { if n < 0 { throw E.bad }; s += "ok\(n)" }
        @discardableResult public func appendInterpolation(_ s: Substring) -> Int { self.s += s; return 1 } } }
func gen(_ n: Int) throws -> T { try "x\(check: n)y\({ n + 1 })\("abc".dropFirst())" }
public func all() -> [String] { [1, -1].map { n in (try? gen(n).s) ?? "failed" } }
