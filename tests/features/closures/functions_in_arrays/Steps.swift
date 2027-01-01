typealias Step = (Int) -> Int

func steps(_ given: @escaping Step) -> [Step] {
    let double: Step = { $0 * 2 }
    let factor = 10
    let scale: Step = { $0 * factor }
    return [given, double, scale]
}

func named() -> [String: () -> String] {
    let hello = { "hello" }
    let bye = { "bye" }
    return ["a": hello, "b": bye]
}
