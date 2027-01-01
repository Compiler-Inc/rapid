struct Box<T> { var t: T }; extension Box: Equatable where T: Equatable {}; extension Box: Hashable where T: Hashable {}; extension Box: Encodable where T: Encodable {}; extension Box: CustomStringConvertible where T: Hashable { var description: String { "B(\(t))" } }
enum E<T> { case a(T), b }; extension E: Equatable where T: Equatable {}
func v() -> [Any] { [Box(t: 1), Box(t: { 1 }), Box(t: "a"), E.a(1), E<String>.b] }
