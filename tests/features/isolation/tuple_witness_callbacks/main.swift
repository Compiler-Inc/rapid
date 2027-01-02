typealias MainJob = @MainActor @Sendable () async -> Int
typealias PlainJob = @Sendable () async -> Int
typealias Job = @isolated(any) @Sendable () async -> Int

protocol Handler {
    func run(_ tasks: (Int, (), (MainJob, PlainJob))) async -> Int
}

struct Runner: Handler {
    func run(_ tasks: (Int, (), (Job, Job))) async -> Int {
        let (offset, _, (first, second)) = tasks
        guard first.isolation === MainActor.shared, second.isolation == nil else { return -1 }
        return await first() + second() + offset
    }
}

func test(_ handler: any Handler) async -> Int {
    await handler.run((2, (), ({ 30 }, { 10 })))
}

print(await test(Runner()))
