public struct Query: ExpressibleByStringInterpolation, CustomStringConvertible {
    public struct StringInterpolation: StringInterpolationProtocol {
        var text = ""
        var values: [Int] = []
        public init(literalCapacity: Int, interpolationCount: Int) { text.reserveCapacity(literalCapacity); values.reserveCapacity(interpolationCount) }
        public mutating func appendLiteral(_ s: String) { text += s }
        public mutating func appendInterpolation(_ n: Int) { values.append(n); text += "?" }
        public mutating func appendInterpolation(raw s: String) { text += s }
        public mutating func appendInterpolation(_ list: [Int], separator: String = ", ") { for (i, n) in list.enumerated() { if i > 0 { text += separator }; appendInterpolation(n) } }
        public mutating func appendInterpolation<T: CustomStringConvertible>(show x: T, times: Int = 1) { for _ in 0..<times { text += x.description } }
    }
    let text: String, values: [Int]
    public init(stringLiteral s: String) { text = s; values = [] }
    public init(stringInterpolation i: StringInterpolation) { text = i.text; values = i.values }
    public var description: String { "\(text) <- \(values)" }
}
public func run(_ q: Query) -> String { q.description }
public func make(_ id: Int, _ name: String) -> [Query] {
    let q: Query = "select \(id) from \(raw: name) where \([1, 2, id]) or \([4, 5], separator: "|")"
    let plain: Query = "all"
    return [q, plain, "x\(show: 2.5, times: 2)", "\(id)", ""]
}
