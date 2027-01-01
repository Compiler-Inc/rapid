// The where clause of an extension can name an alias of the type, one that it inherits, or one that stands for a made-up type.
struct Reader<Base: Sequence> {
    typealias Item = Base.Element
    typealias Items = [Item]
    let base: Base
}

extension Reader where Item: Hashable {
    func different() -> Int { Set(base).count }
}

extension Reader where Item == Int {
    var sum: Int { base.reduce(0, +) }

    // What the extension asks for holds in the types that it declares.
    struct Part {
        let reader: Reader
        func sum() -> Int { reader.base.reduce(0, +) }
    }
}

extension Reader where Items: Hashable {
    func same() -> Bool { Set([Array(base), Array(base)]).count == 1 }
}

extension Reader where Items == [String] {
    var joined: String { base.reduce("", +) }
}

class Holder<Values: Sequence> {
    typealias Value = Values.Element
    var values: Values
    init(_ values: Values) { self.values = values }
    func all() -> [Value] { Array(values) }
}

class Named<Values: Sequence>: Holder<Values> {
    func first(or other: Value) -> Value { all().first ?? other }
}

extension Named where Value == Int {
    func next() -> Int { first(or: 0) + 1 }
}

protocol Telling { var told: String { get } }
extension Int: Telling { var told: String { "int \(self)" } }

struct Outer<A> {
    struct Inner<B> {
        typealias First = A
        let both: (A, B)
    }
}

extension Outer.Inner where First: Telling, B: Telling {
    var text: String { both.0.told + " " + both.1.told }
}

extension Outer.Inner: Telling where First: Telling {
    var told: String { "in " + both.0.told }
}

func tell(_ value: some Telling) -> String { value.told }
