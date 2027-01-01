protocol Measure {
    static var zero: Self { get }
    mutating func add(_ other: Self)
}

protocol Summarizable<Summary> {
    associatedtype Summary: Measure
    var summary: Summary { get }
}

extension Sequence where Element: Summarizable {
    func combinedSummary() -> Element.Summary {
        self.reduce(into: .zero) { $0.add($1.summary) }
    }
}

protocol PlainItem {
    associatedtype Summary: Measure
    var summary: Summary { get }
}

struct Container<Element: PlainItem> {
    typealias Summary = Element.Summary
}

extension Container {
    struct Window<Child: Summarizable<Summary>> {
        typealias Summary = Container.Summary
        var storage: [Child]

        func tailSummary(_ count: Int) -> Summary {
            storage.suffix(count).combinedSummary()
        }

        func headSummary(_ count: Int) -> Summary {
            storage.prefix(count).combinedSummary()
        }
    }
}

struct Score: Measure {
    var total: Int
    static var zero: Score { Score(total: 0) }
    mutating func add(_ other: Score) {
        total += other.total
    }
}

struct PlainRecord: PlainItem {
    var summary: Score
}

struct SummableRecord: Summarizable {
    var summary: Score
}
