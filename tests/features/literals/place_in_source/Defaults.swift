func one(_ f: String = #function) -> String { return f + "1" }
func two(_ n: Int = 3, _ f: () -> Int) -> Int { f() + n }
func use() -> String { one() + "\(two { 4 })" }
