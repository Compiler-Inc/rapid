struct Late: Error {}

func direct(_ body: (()) -> Void) { body(()) }
func kept<Value>(_ value: Value, _ body: @escaping (Value) -> Void) -> () -> Void { { body(value) } }
func text<Value>(of value: Value, _ body: (Value) throws -> String) rethrows -> String { try body(value) }
func finish(_ result: Result<Void, Late>, _ body: @escaping (Result<Void, Late>) -> Void) { body(result) }
func later<Value: Sendable>(_ value: Value, _ body: @Sendable (Value) async -> Int) async -> Int { await body(value) }
