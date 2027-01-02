protocol Sink {
    func accept<each T>(_ items: repeat each T, job: @escaping @MainActor @Sendable () async -> Int) async -> Int
}

struct Reader: Sink {
    func accept<each T>(_ items: repeat each T, job: @escaping @isolated(any) @Sendable () async -> Int) async -> Int {
        guard job.isolation === MainActor.shared else { return -1 }
        var value = await job()
        for _ in repeat each items { value += 1 }
        return value
    }
}

func read(_ sink: any Sink) async {
    print(await sink.accept(job: { 6 }))
    print(await sink.accept(1, "two", job: { 40 }))
}

await read(Reader())
