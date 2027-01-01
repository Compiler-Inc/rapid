import Dispatch

@available(macOS 14.0, *)
struct Item: Sendable {
    let value: Int
}

@available(macOS 14.0, *)
actor Collector {
    var total = 0

    func record(_ item: Item) async {
        total += item.value
    }

    func collect(_ stream: AsyncThrowingStream<Item, any Error>) async throws -> Int {
        for try await item in stream {
            await self.record(item)
        }
        return total
    }

    func collectInGroup(_ stream: AsyncThrowingStream<Item, any Error>) async throws -> Int {
        try await withThrowingDiscardingTaskGroup { group in
            for try await item in stream {
                group.addTask {
                    await self.record(item)
                }
            }
        }
        return total
    }
}

func run() {
    guard #available(macOS 14.0, *) else {
        print("skip")
        return
    }
    let done = DispatchSemaphore(value: 0)
    Task {
        let s1 = AsyncThrowingStream<Item, any Error> { c in
            c.yield(Item(value: 3))
            c.yield(Item(value: 4))
            c.finish()
        }
        let s2 = AsyncThrowingStream<Item, any Error> { c in
            c.yield(Item(value: 10))
            c.yield(Item(value: 5))
            c.finish()
        }
        let c1 = Collector()
        let c2 = Collector()
        let a = try! await c1.collect(s1)
        let b = try! await c2.collectInGroup(s2)
        print(a)
        print(b)
        done.signal()
    }
    done.wait()
}
