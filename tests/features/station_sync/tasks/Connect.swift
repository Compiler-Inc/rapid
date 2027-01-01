@MainActor
final class Session {
    var marks = 0
    func mark() { marks += 1 }
}

extension Reader {
    @discardableResult
    @MainActor
    func connect(session: Session) async throws -> Int {
        async let user = Self.user(session.marks)
        try await ask()
        let id = try await user
        async let answer = sync()
        session.mark()
        let result = await answer
        Task {
            await finish()
            session.mark()
        }
        return result == .done ? id : 0
    }

    private func ask() async throws {}
    private static func user(_ marks: Int) async throws -> Int { marks + 5 }
}
