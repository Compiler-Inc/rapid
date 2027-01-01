struct F7 { var a: (Int) -> Int = { $0 }; var b: @Sendable () async throws -> Void = {}; var c: (@MainActor () -> Void)?; var d: () throws(E7) -> Int = { 1 } }
enum E7: Error { case q }
func runFunctionValues() { for c in Mirror(reflecting: F7()).children { print(c.label!, type(of: c.value), c.value) }; let f: Any = { (x: Int) -> String in "\(x)" }; print(f, (f as? (Int) -> String)?(3) ?? "no", f is (Int) -> Int); print([{ 1 }], type(of: runFunctionValues)) }
