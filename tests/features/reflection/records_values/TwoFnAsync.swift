struct F82 { var b: (@Sendable () async throws -> Void)? = nil; var c: (@MainActor () -> Void)? = nil; var g: ((inout Int, String...) -> (Int, x: Int))? = nil }
func valuesTwoFnAsync() -> [Any] { [F82()] }
func typesTwoFnAsync() -> [Any.Type] { [F82.self] }
