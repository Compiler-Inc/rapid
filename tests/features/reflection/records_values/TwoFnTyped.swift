enum E85: Error { case q }; struct F85 { var d: (() throws(E85) -> Int)? = nil; var o: ((@escaping () -> Void) -> Void)? = nil }
func valuesTwoFnTyped() -> [Any] { [F85()] }
func typesTwoFnTyped() -> [Any.Type] { [F85.self] }
