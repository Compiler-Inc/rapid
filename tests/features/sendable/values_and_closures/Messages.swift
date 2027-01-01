struct Message: Sendable {
    let id: Int
    var body: String
    var urgency: Double?
}

enum Event: Sendable {
    case arrived(Message)
    case dropped(id: Int, reason: String)
    case quiet
}

final class Settings: Sendable {
    let retries: Int8
    let greeting: String

    init(retries: Int8, greeting: String) {
        self.retries = retries
        self.greeting = greeting
    }
}

struct Rule: Sendable {
    let name: String
    let accepts: @Sendable (Message) -> Bool
}
