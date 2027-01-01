// A `some` result depends on each generic parameter around it once, however the type that declares it is reached.
struct Reader<Base: Sequence> {
    typealias Element = Base.Element
    let base: Base
}

extension Reader {
    final class Buffer {
        var items = [Element]()
        init(_ base: Base) { items = Array(base) }

        func use(_ n: Int) -> Int {
            guard let some = try? chunk(n) else { return -1 }
            items.append(contentsOf: some)
            items.append(contentsOf: all())
            return items.count
        }

        private func chunk(_ n: Int) throws -> (some Collection<Element>)? { n > items.count ? nil : items[..<n] }
        func all() -> some Collection<Element> { items }
    }

    struct Pair<Other> {
        let other: Other
        let base: Base
        func first() -> some Sequence<Base.Element> { base.prefix(1) }
        func both<More: Equatable>(_ more: More) -> some Equatable { [more] }
        func use() -> [Element] {
            var all = [Element]()
            all.append(contentsOf: first())
            return all
        }
        func same() -> Bool { both(1) == both(1) }

        struct Deep<Core> {
            let inner: Core
            func text() -> some CustomStringConvertible { "\(inner)" }
            func use() -> String { text().description }
        }
    }
}

extension Reader where Element: Hashable {
    struct Set {
        let reader: Reader
        func unique() -> some Collection<Element> { Swift.Set(reader.base) }
        func use() -> Int { unique().count }
        var once: some Collection<Element> { unique() }
        subscript(n: Int) -> some Collection<Element> { once.prefix(n) }
        func both() -> Int { once.count + self[1].count }
    }
}

func outside(_ buffer: Reader<[Int]>.Buffer) -> Int { buffer.all().reduce(0, +) }
