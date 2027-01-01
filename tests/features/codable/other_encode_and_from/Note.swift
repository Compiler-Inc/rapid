public struct Note: Codable {
    public var x: Int
    public init(x: Int) { self.x = x }
    public init(from other: [Int]) { x = other[0] }
    public func encode(to list: inout [Int]) { list.append(x) }
}
