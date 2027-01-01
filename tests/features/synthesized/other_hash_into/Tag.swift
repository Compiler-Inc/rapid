public struct Tag: Hashable {
    public var x: Int
    public init(x: Int) { self.x = x }
    public func hash(into list: inout [Int]) { list.append(x) }
}
