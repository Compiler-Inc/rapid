extension Space {
    public struct Item: Equatable {
        public var value: Int
        public init(_ value: Int) { self.value = value }
    }
    public struct Box<T> {
        public var value: T
        public init(_ value: T) { self.value = value }
    }
    public typealias Table = [String: (Space.Box<Item>, Item)]
}
