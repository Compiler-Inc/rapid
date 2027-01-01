protocol Badged {
    var badge: Int { get }
}

protocol Greeting {
    func greet(_ other: String) -> String
}

struct Guide: Badged, Greeting {
    let nickname: String
    let badge: Int
    let senior: Bool

    func greet(_ other: String) -> String {
        return senior ? "welcome \(other), I am \(nickname)" : "hi \(other)"
    }
}

final class Robot: Greeting, Badged {
    var uses = 0
    let badge: Int

    init(badge: Int) {
        self.badge = badge
    }

    func greet(_ other: String) -> String {
        uses += 1
        return "unit greets \(other) time \(uses)"
    }
}
