protocol Taker {
    associatedtype Input
    func take(_ value: Input)
}

protocol Giver {
    associatedtype Output
    func give<T: Taker>(to taker: T) where T.Input == Output
}

/// The bound on `Source.Output` stands between the parameters of the type and those of its functions.
struct Counted<Source: Giver>: Giver where Source.Output: CustomStringConvertible {
    typealias Output = Source.Output
    let source: Source

    func give<T: Taker>(to taker: T) where T.Input == Output {
        source.give(to: Counter(next: taker))
    }

    func both<A, B: Taker>(_ note: A, _ taker: B) -> (A, String) where B.Input == Output {
        source.give(to: taker)
        return (note, "\(B.self)")
    }

    final class Counter<Next: Taker>: Taker where Next.Input == Output {
        private var count = 0
        private let next: Next

        init(next: Next) {
            self.next = next
        }

        func take(_ value: Output) {
            count += 1
            print(count, value.description)
            next.take(value)
        }
    }
}

struct List<Element>: Giver {
    typealias Output = Element
    let items: [Element]

    func give<T: Taker>(to taker: T) where T.Input == Element {
        for item in items { taker.take(item) }
    }
}

struct Printer<Input>: Taker {
    let name: String
    func take(_ value: Input) { print(name, value) }
}
