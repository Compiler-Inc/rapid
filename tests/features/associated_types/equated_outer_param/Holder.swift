protocol TagSum: Equatable {
    static var zero: Self { get }
    var value: Int { get }
}

protocol Record {
    associatedtype Tag: TagSum
    associatedtype Pos: Comparable
    var tag: Tag { get }
    var startPos: Pos { get }
}

protocol Entry<Tag> {
    associatedtype Tag: TagSum
    var tag: Tag { get }
}

protocol Measure<Element> {
    associatedtype Element: Record
    func weight(of tag: Element.Tag) -> Int
}

protocol AltMeasure {
    associatedtype Item: Record
    func score(of item: Item) -> Int
}

struct IntTag: TagSum {
    var value: Int
    static var zero: IntTag { IntTag(value: 0) }
}

struct WordRecord: Record {
    var text: String
    var tag: IntTag { IntTag(value: text.count) }
    var startPos: Int { 0 }
}

struct LenMeasure: Measure {
    typealias Element = WordRecord
    func weight(of tag: IntTag) -> Int { tag.value }
}

struct DoubleMeasure: AltMeasure {
    func score(of item: WordRecord) -> Int { item.text.count * 2 }
}

struct Holder<Element: Record> {
    var items: [Element]

    struct Builder {
        var items: [Element]

        func visit(
            using measure: some Measure<Element>,
            _ body: (Element, Element.Pos?) -> Bool
        ) -> Int {
            var total = 0
            for item in items {
                total += measure.weight(of: item.tag)
                if !body(item, item.startPos) { break }
            }
            return total
        }

        func visitAlt<AM: AltMeasure>(
            using measure: AM,
            _ body: (Element.Pos) -> Bool
        ) -> Int where AM.Item == Element {
            var total = 0
            for item in items {
                total += measure.score(of: item)
                if !body(item.startPos) { break }
            }
            return total
        }
    }
}

extension Holder: Entry {
    typealias Tag = Element.Tag
    var tag: Tag { items.first?.tag ?? .zero }
}

extension Holder {
    struct Wrap: Entry {
        typealias Tag = Holder.Tag
        var value: Element
        var tag: Tag { value.tag }
    }

    struct Handle<Child: Entry<Holder.Tag>> {
        typealias Tag = Holder.Tag
        var child: Child
    }

    struct LeafRef {
        typealias Wrap = Holder.Wrap
        typealias Handle = Holder.Handle
        var item: Wrap
    }

    struct Node: Entry {
        typealias Tag = Holder.Tag
        typealias Wrap = Holder.Wrap
        typealias Handle = Holder.Handle
        var tag: Tag
    }
}

extension Holder.LeafRef {
    func read<R>(body: (Handle<Wrap>) -> R) -> R {
        body(Handle(child: item))
    }
}

extension Holder.Node {
    func readLeaf<R>(_ wrap: Wrap, body: (Handle<Wrap>) -> R) -> R {
        body(Handle(child: wrap))
    }

    func readInner<R>(body: (Handle<Self>) -> R) -> R {
        body(Handle(child: self))
    }
}
