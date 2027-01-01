enum Channel {}

extension Channel {
    protocol Decodable { init(receiving value: Int) }
    protocol Encodable { var outgoing: Int { get } }
    typealias Duplex = Decodable & Encodable
}

extension Channel {
    struct Relay {
        static func receive<T: Decodable>(_ n: Int) -> T { T(receiving: n) }
        static func send(_ item: some Encodable) -> Int { forward(item) }
        private static func forward(_ item: some Channel.Encodable) -> Int {
            item.outgoing
        }
    }
}
