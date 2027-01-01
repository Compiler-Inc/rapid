protocol P87 {}; struct S87: P87 { var a = 1 }
func op87() -> some P87 { S87() }; func ge87<T>(_ t: T) -> some Any { [t] }
func valuesTwoOpaqueFn() -> [Any] { [op87(), ge87(1)] }
func typesTwoOpaqueFn() -> [Any.Type] { [] }
