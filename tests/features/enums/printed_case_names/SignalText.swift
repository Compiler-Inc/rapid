func name(_ signal: Signal) -> String {
    return "\(signal)"
}

func names(_ signals: [Signal]) -> [String] {
    var result: [String] = []
    for signal in signals {
        result.append(name(signal))
    }
    return result
}
