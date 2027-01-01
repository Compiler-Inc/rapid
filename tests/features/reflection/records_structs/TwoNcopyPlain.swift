struct F71: ~Copyable { var a = 1; let b = "x" }
func valuesTwoNcopyPlain() -> [Any] { [] }
func typesTwoNcopyPlain() -> [Any.Type] { [] }
func use71() -> Int { let f = F71(); return f.a }
