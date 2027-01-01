enum Action {
    case plain
    case run(name: String = "none", body: (Int) -> Int = { $0 })
    case auto(Int = 4)

    var text: String {
        switch self {
        case .plain: "plain"
        case .run(let name, let body): "\(name) \(body(5))"
        case .auto(let n): "\(n)"
        }
    }
}

enum Place: Equatable {
    case at(Double = 1.5, y: Double = .zero)
    case named(String = "x".uppercased())
}
