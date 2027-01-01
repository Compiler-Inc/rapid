struct ConsNote { var text: String; consuming func m() -> Int { text.count } }
func badForceConsuming(_ x: borrowing ConsNote?) -> Int { x!.m() }
