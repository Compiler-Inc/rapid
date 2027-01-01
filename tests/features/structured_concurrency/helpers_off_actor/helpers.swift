/// Runs work in a group of its own and gives back the one result.
public func offActor<Answer: Sendable>(
    priority: TaskPriority? = nil,
    @_implicitSelfCapture work: @Sendable @escaping () async -> Answer
) async -> Answer {
    await withTaskGroup(of: Answer.self) { group in
        group.addTask(priority: priority) {
            await work()
        }
        return await group.next()!
    }
}

public func offActorThrowing<Answer: Sendable>(
    priority: TaskPriority? = nil,
    @_implicitSelfCapture work: @Sendable @escaping () async throws -> Answer
) async throws -> Answer {
    try await withThrowingTaskGroup(of: Answer.self) { group in
        group.addTask(priority: priority) {
            try await work()
        }
        return try await group.next()!
    }
}
