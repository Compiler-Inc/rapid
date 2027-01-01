struct Cell<Value> {
    static subscript(_ value: Value, times count: Int) -> [Value] { Array(repeating: value, count: count) }
}

func cells() -> [Int] { Cell[4, times: 2] }
