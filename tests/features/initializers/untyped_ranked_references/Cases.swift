struct RankedDeque<Element> {
    var items: [Element]
    init() { self.items = [] }
    init(_ items: [Element]) { self.items = items }
    init<S: Sequence>(_ source: S) where S.Element == Element { self.items = Array(source) }
    init(repeating value: Element, count: Int) { self.items = Array(repeating: value, count: count) }
    @_disfavoredOverload
    init(_ single: Element) { self.items = [single] }
}

extension RankedDeque {
    static func fromLabelled(_ xs: [Element]) -> RankedDeque {
        let make = RankedDeque.init(_:)
        return make(xs)
    }
    static func fromSelfLabelled(_ xs: [Element]) -> RankedDeque {
        let make = Self.init(_:)
        return make(xs)
    }
    static func fromSpecLabelled(_ xs: [Int]) -> RankedDeque<Int> {
        let make = RankedDeque<Int>.init(_:)
        return make(xs)
    }
    static func fromRepeated(_ value: Element, count: Int) -> RankedDeque {
        let make = Self.init(repeating:count:)
        return make(value, count)
    }
    static func mapSelf(_ groups: [[Element]]) -> [RankedDeque] {
        groups.map(Self.init)
    }
    static func mapLabelled(_ groups: [[Element]]) -> [RankedDeque] {
        groups.map(RankedDeque.init(_:))
    }
}

struct RankedCond<Element> {
    var value: Element
    init(_ value: Element) { self.value = value }
}

extension RankedCond where Element: Equatable {
    init(eq value: Element) { self.value = value }
}

struct RankedStatic {
    static func pick(_ x: Int) -> Int { x + 10 }
    static func pick<T: Sequence>(_ seq: T, _ fallback: Int) -> Int { fallback }
    static func pick<T: Sequence>(labelled seq: T) -> Int { 0 }
}

func run() {
    let a = RankedDeque<Int>.fromLabelled([1, 2])
    let b = RankedDeque<Int>.fromSelfLabelled([3, 4])
    let c = RankedDeque<Int>.fromSpecLabelled([5])
    let d = RankedDeque<String>.fromRepeated("ok", count: 2)
    let e = RankedDeque<Int>.mapSelf([[6], [7, 8]]).map { $0.items }
    let f = RankedDeque<Int>.mapLabelled([[9]]).map { $0.items }
    let makeCond = RankedCond<Int>.init
    let g = makeCond(11).value
    let pickFn = RankedStatic.pick
    let h = pickFn(5)
    print(a.items, b.items, c.items, d.items)
    print(e, f, g, h)
}
