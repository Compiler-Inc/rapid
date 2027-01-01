struct Failure: Error {}
actor Counter {
    var number: Int
    init(value: Int) async throws {
        if value < 0 { throw Failure() }
        self.number = value
    }
    init(start: Int) async throws {
        print(#isolation == nil)
        try await self.init(value: start)
        await Task.yield()
        print(#isolation === self)
        number += 1
    }
}

let counter = try await Counter(start: 41)
print(await counter.number)
do {
    _ = try await Counter(start: -1)
} catch {
    print("failed")
}
