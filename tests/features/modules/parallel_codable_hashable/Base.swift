import Foundation

public struct Envelope: Codable, Equatable, Hashable {
    public var header: Header
    public var payload: Payload
    public var tags: [Tag]

    public init(header: Header, payload: Payload, tags: [Tag]) {
        self.header = header
        self.payload = payload
        self.tags = tags
    }
}

public func roundTrip(_ env: Envelope) -> Bool {
    guard let data = try? JSONEncoder().encode(env),
          let decoded = try? JSONDecoder().decode(Envelope.self, from: data) else {
        return false
    }
    return decoded == env && decoded.hashValue == env.hashValue
}
