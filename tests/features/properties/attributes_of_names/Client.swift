public final class Client {
    public let name: String
    var changes: [String] = []

    public init(_ name: String) { self.name = name }

    @_spi(Internal) public lazy var token: String = makeToken()
    @_disfavoredOverload public lazy var limit = name.count * 10
    @_spi(Internal) public var retries = 1 {
        didSet { changes.append("retries \(oldValue) to \(retries)") }
    }

    private func makeToken() -> String {
        changes.append("token made")
        return "token of " + name
    }
}
