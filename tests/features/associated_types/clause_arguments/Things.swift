struct Plain: Holder<Int> {
    var item: Item = 7
    func weight() -> Int { Item.bitWidth }
}

struct Added {}
extension Added: Holder<Int8> {
    func weight() -> Int { 1 }
}

struct Listed<Value> {}
extension Listed: Holder<[Value]> {
    func weight() -> Int { 2 }
}

struct Twice<Value>: Holder<(Value, Value)> {
    func weight() -> Int { 3 }
}

struct Magnitudes<Value> { var value: Value }
extension Magnitudes: Holder<Value.Magnitude> where Value: Numeric {
    func weight() -> Int { 4 }
}

enum Level: UInt8, Holder<Bool> {
    case low, high
    func weight() -> Int { Int(rawValue) }
}

class Base: Holder<Int32> {
    func weight() -> Int { 5 }
}

final class Derived: Base {}

struct Both: Holder<Int> & Pairing<Int8, String> {
    func weight() -> Int { 6 }
}

struct Short: Shorts {
    func weight() -> Int { 7 }
}

struct Outer: Holder<Outer.Inner> {
    struct Inner { var a = 1, b = 2 }
    func weight() -> Int { 8 }
}

struct Transform: Holder<(Int) -> Int> {
    func weight() -> Int { 9 }
}

struct Tally: Counter {
    func weight() -> Int { 10 }
}

struct Slim: Narrow {
    func weight() -> Int { 12 }
}

struct Marked: Tagged<Double> {
    typealias Tag = Bool
    func weight() -> Int { 11 }
}

struct Numbered: Kind<Int> {}
struct Named: Kind<String> {}

struct Up: Sequence, IteratorProtocol<Int> {
    var last = 0
    mutating func next() -> Int? {
        last += 1
        return last < 4 ? last : nil
    }
}

struct Ups: Sequence<Int> {
    func makeIterator() -> Up { Up() }
}

func more(_ item: Plain.Item) -> Int { item + 1 }
