public enum Space {
    public struct Value {
        public let number: Int
        public init(_ number: Int) { self.number = number }
    }
}
protocol Storable: Codable {}
protocol Record: Storable {}
extension Space.Value: Record {}
