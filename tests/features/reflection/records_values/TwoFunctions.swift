struct F86 { var a: (Int) -> Int = { $0 } }
func valuesTwoFunctions() -> [Any] { [F86()] }
func typesTwoFunctions() -> [Any.Type] { [F86.self] }
