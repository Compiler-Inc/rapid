/// Nothing but a getter for each element: the generic algorithms ask for one that lends it.
struct Ring<Element>: Collection {
    let base: [Element]
    var startIndex: Int { 0 }
    var endIndex: Int { base.count * 2 }
    func index(after i: Int) -> Int { i + 1 }
    subscript(i: Int) -> Element { base[i % base.count] }
}

struct Squares: RandomAccessCollection {
    let count: Int
    var startIndex: Int { 0 }
    var endIndex: Int { count }
    subscript(i: Int) -> Int { i * i }
}

struct Table: Collection {
    var rows: [(name: String, size: Int)]
    var startIndex: Int { rows.startIndex }
    var endIndex: Int { rows.endIndex }
    func index(after i: Int) -> Int { rows.index(after: i) }
    subscript(i: Int) -> (name: String, size: Int) { rows[i] }
}

final class Part {
    let id: Int
    init(_ id: Int) { self.id = id }
    deinit { print("free part \(id)") }
}

/// Each element is made when it is asked for, so it lives only as long as it is lent.
struct Factory: Collection {
    var startIndex: Int { 0 }
    var endIndex: Int { 3 }
    func index(after i: Int) -> Int { i + 1 }
    subscript(i: Int) -> Part { Part(i) }
}

protocol Shelf {
    associatedtype Item
    var top: Item { get }
    subscript(at place: Int) -> Item { get }
}

struct Books: Shelf {
    var top: String { "atlas" }
    subscript(at place: Int) -> String { "book \(place)" }
}

func both<S: Shelf>(_ s: S) -> [S.Item] { [s.top, s[at: 4]] }

func summary<C: Collection>(_ c: C) -> String {
    guard let first = c.first else { return "nothing" }
    var text = "\(c.count) from \(first):"
    for e in c.dropFirst() { text += " \(e)" }
    return text
}

func total<C: Collection>(_ c: C) -> Int where C.Element == Int { c.reduce(0, +) }
