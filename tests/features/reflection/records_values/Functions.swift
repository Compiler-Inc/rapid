struct F75 { var a: (Int) -> Int = { $0 }; var b: @Sendable () async throws -> Void = {}; var d: () throws(E75) -> Int = { 1 }; var g: (inout Int, String...) -> (Int, x: Int) = { _, _ in (1, 2) } }; enum E75: Error { case q }
struct M75 { var c: (@MainActor () -> Void)? = nil; var o: (@escaping () -> Void) -> Void = { _ in }; var k: @convention(c) (Int) -> Int = { $0 } }
func valuesFunctions() -> [Any] { [F75(), M75()] }
func typesFunctions() -> [Any.Type] { [F75.self, M75.self] }
