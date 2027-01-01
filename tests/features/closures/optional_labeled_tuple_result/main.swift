func read<T, E>(_ f: () throws(E) -> (T, found: Bool)?) throws(E) -> T {
    let result = try f()!
    precondition(result.found)
    return result.0
}

func wrap<T, E>(_ f: () throws(E) -> (T, found: Bool)) throws(E) -> T {
    try read(f)
}

func nested(_ f: @escaping () -> (id: Int, pair: (String, Bool))) -> (id: Int, pair: (String, Bool))? {
    let lifted: () -> (id: Int, pair: (String, Bool))? = f
    return lifted()
}

func readLater<T, E>(_ f: @Sendable () async throws(E) -> (T, found: Bool)?) async throws(E) -> T {
    try await f()!.0
}

func wrapLater<T, E>(_ f: @Sendable () async throws(E) -> (T, found: Bool)) async throws(E) -> T {
    try await readLater(f)
}

print(wrap { ("yes", true) })
let record = nested { (7, ("hi", false)) }!
print(record.id, record.pair.0, record.pair.1)
print(await wrapLater { (42, true) })

enum Stop: Error { case missing }
func fail() throws(Stop) -> (Int, found: Bool) { throw .missing }
do {
    _ = try wrap(fail)
} catch {
    print("caught")
}
