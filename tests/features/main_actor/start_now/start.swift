@MainActor
public extension MainActor {
    @discardableResult
    static func begin<Success: Sendable>(
        priority: TaskPriority? = nil,
        @_inheritActorContext @_implicitSelfCapture operation: sending @MainActor @escaping () async -> Success
    ) -> Task<Success, Error> {
        if #available(iOS 26.0, macOS 26.0, *) {
            Task.immediate(priority: priority, operation: operation)
        } else {
            Task.beginOnMain(priority: priority, operation)
        }
    }

    @discardableResult
    static func begin<Success: Sendable>(
        priority: TaskPriority? = nil,
        @_inheritActorContext @_implicitSelfCapture operation: sending @MainActor @escaping () async throws -> Success
    ) -> Task<Success, any Error> {
        if #available(iOS 26.0, macOS 26.0, *) {
            Task.immediate(priority: priority, operation: operation)
        } else {
            Task.beginOnMain(priority: priority, operation)
        }
    }
}

@MainActor
private extension Task where Failure == Error {
    @_silgen_name("$sScTss5Error_pRs_rlE16startOnMainActor8priority_ScTyxsAA_pGScPSg_xyYaYbKScMYccntFZ")
    @discardableResult
    static func beginOnMain(
        priority: TaskPriority? = nil,
        @_inheritActorContext @_implicitSelfCapture _ work: consuming @Sendable @escaping @MainActor () async throws -> Success
    ) -> Task<Success, Error>
}
