@globalActor actor Queue { static let shared = Queue() }

typealias Work = @Queue @Sendable () async -> Int
typealias Callback = @isolated(any) @Sendable () async -> Int

protocol Handler {
    func run(_ task: Work??) async -> Int
}

struct Runner: Handler {
    func run(_ task: Callback??) async -> Int {
        guard let outer = task else { return 0 }
        guard let work = outer else { return 1 }
        guard work.isolation === Queue.shared else { return -1 }
        return await work()
    }
}

func check(_ handler: any Handler) async {
    print(await handler.run(nil))
    print(await handler.run(.some(nil)))
    print(await handler.run(.some(.some({ 42 }))))
}

await check(Runner())
