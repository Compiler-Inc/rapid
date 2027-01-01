protocol Numbered: Sendable {
    var number: Int { get }
}

final class Token: Numbered {
    let number: Int
    init(_ n: Int) { number = n }
    deinit {
        MainActor.preconditionIsolated()
        print("field", number)
    }
}

struct Envelope: Numbered {
    let token: Token
    var number: Int { token.number }
}
