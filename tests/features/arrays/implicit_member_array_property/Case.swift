enum Item: String {
    case alpha
    case beta
    case gamma
}

extension Array where Element == Item {
    var summary: String {
        return map(\.rawValue).joined(separator: ",")
    }
}

func take(_ s: String) {
    print(s)
}

func run() {
    take([.gamma, .beta, .alpha].summary)
}
