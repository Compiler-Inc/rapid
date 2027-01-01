protocol Named {
    static var name: String { get }
}

protocol Rated {
    static var rate: Int { get }
}

protocol Shown {
    init(number: Int)
    static func about() -> String
    mutating func add(_ more: Int)
    func show(_ extra: Int) -> String
    func compare<Other: Rated>(_ other: Other) -> Int
}

protocol Source {
    associatedtype Item: Rated
    func item() -> Item
}

struct Label<Item: Named> {
    var item: Item
}

/* The arguments of these two already say that Tag is Named. The conformance asks for it all the same. */
struct Shelf<Content, Tag, Score> {
    var number: Int
}

extension Shelf: Shown where Content == Label<Tag>, Tag: Named, Score: Rated {
    static func about() -> String {
        return "\(Tag.name) of \(Score.rate)"
    }

    mutating func add(_ more: Int) {
        number += more * Score.rate
    }

    func show(_ extra: Int) -> String {
        return "\(Tag.name) \(Score.rate) \(number + extra)"
    }

    func compare<Other: Rated>(_ other: Other) -> Int {
        return Other.rate * 100 + Score.rate
    }
}

struct Pair<First: Named, Second: Rated>: Rated {
    static var rate: Int {
        return First.name.count * 1000 + Second.rate
    }
}

struct Nested<Before, Content, Tag, After> {}

extension Nested: Source where Before: Rated, Content == [Label<Tag>], Tag: Named, After: Rated {
    func item() -> Pair<Tag, After> {
        return Pair()
    }
}
