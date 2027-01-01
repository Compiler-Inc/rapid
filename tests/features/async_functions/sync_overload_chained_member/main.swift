struct BoxedFuture<Value> {
    let value: Value
    func get() async throws -> Value { value }
}

protocol OptionKey {
    associatedtype Value
}

struct IntKey: OptionKey {
    typealias Value = Int
}

protocol OptionSource {
    func fetch<O: OptionKey>(_ option: O) -> BoxedFuture<O.Value>
}

extension OptionSource {
    func fetch<O: OptionKey>(_ option: O) async throws -> O.Value {
        return try await self.fetch(option).get()
    }
}

struct Source: OptionSource {
    func fetch<O: OptionKey>(_ option: O) -> BoxedFuture<O.Value> {
        BoxedFuture(value: 42 as! O.Value)
    }
}

func run() async throws -> Int {
    let s = Source()
    return try await s.fetch(IntKey())
}

@main
enum App {
    static func main() async throws {
        print(try await run())
    }
}
