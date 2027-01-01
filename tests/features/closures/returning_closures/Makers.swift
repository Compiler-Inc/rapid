func multiplier(_ factor: Int) -> (Int) -> Int {
    return { $0 * factor }
}

func compose(_ outer: @escaping (Int) -> Int, _ inner: @escaping (Int) -> Int) -> (Int) -> Int {
    return { outer(inner($0)) }
}

func curriedLine(_ prefix: String) -> (Double) -> (Bool) -> String {
    return { number in
        return { flag in
            "\(prefix) \(number) \(flag)"
        }
    }
}
