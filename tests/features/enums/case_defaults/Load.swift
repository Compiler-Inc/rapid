enum Load<T> {
    case nothing
    case some(T, [T] = [])
    case both(Int = 2, String? = nil, then: @Sendable (Int) -> Int = { $0 + 1 })

    var size: Int {
        switch self {
        case .nothing: 0
        case .some(_, let rest): rest.count + 1
        case .both(let i, let s, let f): f(i) + (s?.count ?? 0)
        }
    }
}
