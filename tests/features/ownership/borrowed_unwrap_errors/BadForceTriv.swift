struct TrivVal { var a: Int; func m() -> Int { a } }
func badForceTriv(_ x: borrowing TrivVal?) -> Int { x!.m() }
