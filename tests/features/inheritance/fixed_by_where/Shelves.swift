protocol Source { associatedtype Item; func make() -> Item }
struct Words: Source { func make() -> String { "word" } }
struct Pairs: Source { func make() -> (Int, String) { (4, "four") } }

class Shelf<S: Source> {
    let source: S
    init(_ source: S) { self.source = source }
    func put(_ item: S.Item) -> String { "shelf \(item)" }
    func last(_ items: [S.Item]) -> S.Item? { items.last }
    var top: S.Item { source.make() }
    subscript(_ n: Int) -> S.Item { source.make() }
}

// The slots of Shelf take any item by its address, those of WordShelf a String in registers.
class WordShelf<S: Source>: Shelf<S> where S.Item == String {
    override func put(_ item: String) -> String { "words " + item }
    override func last(_ items: [String]) -> String? { items.first }
    override var top: String { "top " + source.make() }
    override subscript(_ n: Int) -> String { String(repeating: "x", count: n) }
}

final class LoudShelf<S: Source>: WordShelf<S> where S.Item == String {
    override func put(_ item: S.Item) -> String { "loud " + super.put(item) }
}

class Fixed<S: Source> where S.Item == String {
    func written(_ item: S.Item) -> String { "written " + item }
    func plain(_ item: String) -> String { "plain " + item }
}
class Below<S: Source>: Fixed<S> where S.Item == String {
    override func written(_ item: String) -> String { "below " + super.written(item) }
    override func plain(_ item: S.Item) -> String { "below " + super.plain(item) }
}
