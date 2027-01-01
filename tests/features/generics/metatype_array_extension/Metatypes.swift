protocol Named {
    static var label: String { get }
}

struct First: Named {
    static let label = "first"
}

struct Second: Named {
    static let label = "second"
}

extension BidirectionalCollection where Element == Named.Type {
    func labels() -> [String] {
        map { $0.label }
    }
}

func runMetatypeArrays() -> String {
    let one = [First.self].labels().joined(separator: ",")
    let two = [First.self, Second.self].labels().joined(separator: ",")
    return "\(one) | \(two)"
}
