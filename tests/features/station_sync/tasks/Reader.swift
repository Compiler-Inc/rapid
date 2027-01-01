import Foundation

enum Result2: Sendable, Equatable { case notConnected, done, stopped }

actor Reader {
    private struct Waiting {
        let id: UUID
        let run: Task<Result2, Never>
        let deadline: Date?
        var waiters: Int
    }

    private var runs: [Task<Result2, Never>] = []
    private var waiting: Waiting?
    private var isDeferred = false
    private let isSignedIn: @Sendable () -> Bool
    private let name: @Sendable () async -> String?
    private(set) var log: [String] = []

    static let budget: TimeInterval = 20

    init(signedIn: Bool) {
        self.init(isSignedIn: { signedIn }, name: { await MainActor.run { Names.shared.current } })
    }

    init(isSignedIn: @escaping @Sendable () -> Bool, name: @escaping @Sendable () async -> String?) {
        self.isSignedIn = isSignedIn
        self.name = name
    }

    nonisolated static var isAvailable: Bool { true }

    var isBusy: Bool { !runs.isEmpty }

    @discardableResult
    func sync() async -> Result2 {
        if isDeferred {
            isDeferred = false
        }
        return await sync(deadline: nil, context: nil)
    }

    struct Context: Sendable { let setup: Int }

    private func sync(deadline: Date?, context: Context? = nil) async -> Result2 {
        guard isSignedIn() else {
            return .notConnected
        }
        if var queued = waiting, !queued.run.isCancelled, queued.deadline == nil || deadline != nil {
            queued.waiters += 1
            waiting = queued
            let queuedID = queued.id
            let queuedRun = queued.run
            return await withTaskCancellationHandler {
                await queuedRun.value
            } onCancel: {
                Task { await self.release(for: queuedID) }
            }
        }
        let id = UUID()
        let run = Task {
            await perform(id: id, context: context)
        }
        runs.append(run)
        waiting = Waiting(id: id, run: run, deadline: deadline, waiters: 1)
        let result = await withTaskCancellationHandler {
            await run.value
        } onCancel: {
            Task { await self.cancel(id: id, run: run) }
        }
        runs.removeAll { $0 == run }
        return result
    }

    private func release(for id: UUID) {
        guard var queued = waiting, queued.id == id else {
            return
        }
        queued.waiters = max(0, queued.waiters - 1)
        if queued.waiters == 0 {
            waiting = nil
            queued.run.cancel()
        } else {
            waiting = queued
        }
    }

    private func cancel(id: UUID, run: Task<Result2, Never>) {
        if waiting?.id == id {
            release(for: id)
        } else {
            run.cancel()
        }
    }

    private func perform(id: UUID, context: Context?) async -> Result2 {
        if waiting?.id == id {
            waiting = nil
        }
        let started = ContinuousClock.now
        let name = await name() ?? "nobody"
        log.append("\(name) \(context?.setup ?? 0) \(Self.elapsed(since: started) >= 0)")
        return Task.isCancelled ? .stopped : .done
    }

    static func elapsed(since start: ContinuousClock.Instant) -> Int {
        let elapsed = ContinuousClock.now - start
        let (seconds, attoseconds) = elapsed.components
        return max(0, Int(seconds * 1_000 + attoseconds / 1_000_000_000_000_000))
    }

    func finish() async -> Result2 {
        let other = Task {
            await note("before")
            if isSignedIn() {
                await note("after")
            }
        }
        let outcome = await sync(deadline: .now, context: Context(setup: 4))
        await other.value
        return outcome
    }

    private func note(_ text: String) async { log.append(text) }
}

@MainActor
final class Names {
    static let shared = Names()
    var current: String? = "main"
}
