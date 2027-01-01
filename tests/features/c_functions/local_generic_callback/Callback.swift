typealias Filter = @convention(c) (Int32) -> Int32

func evaluate(_ filter: Filter, _ input: Int32) -> Int32 {
    filter(input)
}

func adjust<T>(_ label: T, _ value: Int32) -> (T, Int32) {
    func next(_ n: Int32) -> Int32 { n + 1 }
    let twice = evaluate(next, evaluate(next, value))
    return (label, next(twice))
}

func squared<T>(_ label: T, _ value: Int32) -> (T, Int32) {
    let square: Filter = { $0 * $0 }
    return (label, evaluate(square, value))
}
