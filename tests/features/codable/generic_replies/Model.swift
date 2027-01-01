import Foundation

enum Service {
    static let decoder: JSONDecoder = {
        let made = JSONDecoder()
        made.keyDecodingStrategy = .convertFromSnakeCase
        made.dateDecodingStrategy = .iso8601
        return made
    }()

    struct Reply<T: Decodable>: Decodable {
        let data: T?
        let error: Failure?
        let meta: Meta

        struct Meta: Decodable {
            let page: Int
            let hasMore: Bool
        }
    }

    struct Failure: Decodable, Error, LocalizedError {
        let code: Int
        let message: String
        var errorDescription: String? { "\(code): \(message)" }
    }

    static func parse<T: Decodable>(_ text: String, as type: T.Type = T.self) throws -> T {
        let reply = try decoder.decode(Reply<T>.self, from: Data(text.utf8))
        if let error = reply.error { throw error }
        guard let data = reply.data else { throw Failure(code: reply.meta.page, message: "empty") }
        return data
    }
}

struct Event: Decodable {
    let startsAt: Date
    let userName: String
}

func about(_ text: String) -> String {
    do {
        let event: Event = try Service.parse(text)
        return "\(event.userName) \(event.startsAt.timeIntervalSince1970)"
    } catch {
        return error.localizedDescription
    }
}
