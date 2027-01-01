/* The thunks that start a task are in every object that starts one. */
final class WorkQueue: Sendable {
    private let continuation: AsyncStream<@Sendable () async -> Void>.Continuation
    private let worker: Task<Int, Never>

    init(priority: TaskPriority = .utility) {
        let (stream, continuation) = AsyncStream<@Sendable () async -> Void>.makeStream()
        self.continuation = continuation
        worker = Task(priority: priority) {
            var done = 0
            for await work in stream {
                await work()
                done += 1
            }
            return done
        }
    }

    func enqueue(_ work: @escaping @Sendable () async -> Void) { continuation.yield(work) }

    func finish() async -> Int {
        continuation.finish()
        return await worker.value
    }
}
