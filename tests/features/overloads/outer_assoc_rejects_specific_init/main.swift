struct DefaultKey: CodingKey {
    var stringValue: String { "" }
    init?(stringValue: String) { nil }
    var intValue: Int? { nil }
    init?(intValue: Int) { nil }
}
struct EmptyContainer<K: CodingKey>: KeyedEncodingContainerProtocol {
    typealias Key = K
    let codingPath: [any CodingKey] = []
    init() {}
    init() where K == DefaultKey {}
    func encodeNil(forKey: K) throws {}
    func encode<T: Encodable>(_: T, forKey: K) throws {}
    func nestedContainer<N: CodingKey>(keyedBy: N.Type, forKey: K) -> KeyedEncodingContainer<N> {
        .init(EmptyContainer<N>())
    }
    func nestedUnkeyedContainer(forKey: K) -> any UnkeyedEncodingContainer { fatalError() }
    func superEncoder() -> any Encoder { fatalError() }
    func superEncoder(forKey: K) -> any Encoder { fatalError() }
}
func makeContainer<K: CodingKey>(keyedBy: K.Type) -> KeyedEncodingContainer<K> {
    .init(EmptyContainer())
}
struct SampleKey: CodingKey {
    var stringValue: String { "k" }
    init?(stringValue: String) { nil }
    var intValue: Int? { nil }
    init?(intValue: Int) { nil }
}
let _ = makeContainer(keyedBy: SampleKey.self)
let _ = EmptyContainer()
print("ok")
