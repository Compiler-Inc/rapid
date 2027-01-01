import Contracts

enum Failure: Error { case invalid }
struct Default: Operation {}
struct DoubleValue: Operation {
    func perform(_ value: Int) async throws -> Int {
        if value < 0 { throw Failure.invalid }
        return 2 * value
    }
}

func run<T: Operation>(_ op: T, _ value: Int) async {
    do { print(try await op.perform(value)) }
    catch { print("caught") }
}

await run(Default(), 3)
await run(DoubleValue(), 9)
await run(DoubleValue(), -1)
