enum Loadable<Value: Equatable>: Equatable {
    case idle
    case loaded(Value)
    case failed(Failure)
}

struct Report: Codable, Hashable {
    let last: Failure?
    let all: [Failure]
    let byName: [String: Failure]
    let rank: Rank
}
