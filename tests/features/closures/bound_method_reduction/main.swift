protocol Step: Sendable {
    func run(next: @Sendable () async throws -> Void) async throws
}

struct Action: Step {
    let id: Int
    func run(next: @Sendable () async throws -> Void) async throws {
        print(id)
        try await next()
    }
}

func execute(_ actions: [any Step], _ body: @escaping @Sendable () async throws -> Void) async throws {
    let all = actions.lazy.reversed()
        .map { $0.run(next:) }
        .reduce(body) { prior, run in
            { try await run(prior) }
        }
    try await all()
}

try await execute([Action(id: 1), Action(id: 2)]) { print("end") }
