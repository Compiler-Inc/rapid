protocol ItemContainer: ExpressibleByArrayLiteral {
    init<S: Sequence>(_ items: S) where S.Element == Int
}

extension ItemContainer {
    init(_ item: Int) { self.init(CollectionOfOne(item)) }
    init(_ items: Int...) { self.init(items) }
    init(arrayLiteral elements: Int...) { self.init(elements) }
}

protocol RowContainer: ItemContainer {}

struct Grid {
    struct Header: RowContainer {
        var values: [Int]
        init<S: Sequence>(_ items: S) where S.Element == Int { self.values = Array(items) }
        init(_ raw: [Int]) throws { self.values = raw }
        init(tag: String) { self.values = [tag.count] }
    }
    let header: Header
}

extension Grid {
    init(top header: Header = Header()) {
        self.header = header
    }
}

struct Pair {
    let which: String
    init(_ values: Int...) { self.which = "unlabeled:\(values.count)" }
    init(named values: Int...) { self.which = "named:\(values.count)" }
}

func run() {
    let g = Grid()
    let p = Pair()
    print(g.header.values.count, p.which)
}
