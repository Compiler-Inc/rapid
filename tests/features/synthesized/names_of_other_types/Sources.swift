/* Types of the same names that belong to types nobody below inherits from. */
class Source<Output> {
    typealias Failure = Never
    var last: Output?
}

protocol Ranked {
    associatedtype Rank
    var rank: Rank { get }
}

struct Place: Ranked {
    let rank: Double
}
