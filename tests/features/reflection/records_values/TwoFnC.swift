struct F83 { var k: (@convention(c) (Int) -> Int)? = nil; var b: (@convention(block) (Int) -> Void)? = nil }
func valuesTwoFnC() -> [Any] { [F83()] }
func typesTwoFnC() -> [Any.Type] { [F83.self] }
