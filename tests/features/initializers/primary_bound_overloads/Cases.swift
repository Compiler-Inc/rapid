struct PrimaryBag<Element> {
    var items: [Element]
    var tag: String

    init(_ elements: some Sequence<Element>) {
        self.items = Array(elements)
        self.tag = "seq"
    }

    init(_ elements: some Collection<Element>) {
        self.items = Array(elements)
        self.tag = "col"
    }
}

extension PrimaryBag: ExpressibleByArrayLiteral {
    init(arrayLiteral elements: Element...) {
        self.init(elements)
    }
}

protocol BaseBox<Item> {
    associatedtype Item
    var item: Item { get }
}

protocol RefinedBox<Item>: BaseBox {}

struct ConcreteRefined<Item>: RefinedBox, Equatable where Item: Equatable {
    var item: Item
}

struct ConcreteBase<Item>: BaseBox {
    var item: Item
}

func pickOpaque<E>(_ xs: some Sequence<E>) -> String { "seq" }
func pickOpaque<E>(_ xs: some Collection<E>) -> String { "col" }

func pickConcrete(_ xs: some Sequence<Int>) -> String { "seq-int" }
func pickConcrete(_ xs: some Collection<Int>) -> String { "col-int" }

func pickWhere<E, S: Sequence<E>>(_ xs: S) -> String { "seq-w" }
func pickWhere<E, C: Collection<E>>(_ xs: C) -> String { "col-w" }

func pickUser<E>(_ box: some BaseBox<E>) -> String { "base" }
func pickUser<E>(_ box: some RefinedBox<E>) -> String { "refined" }

func pickComp<E>(_ box: some BaseBox<E>) -> String { "plain" }
func pickComp<E>(_ box: some BaseBox<E> & Equatable) -> String { "eq" }

func callGeneric<E>(_ xs: [E]) -> (String, String) {
    (pickOpaque(xs), pickWhere(xs))
}

func run() {
    let bag: PrimaryBag<Int> = [1, 2, 3]
    let seqOnly = PrimaryBag<Int>(AnySequence([4, 5]))
    let g = callGeneric([6, 7])
    let c = pickConcrete([8, 9])
    let u1 = pickUser(ConcreteBase(item: 1))
    let u2 = pickUser(ConcreteRefined(item: 2))
    let p1 = pickComp(ConcreteBase(item: 3))
    let p2 = pickComp(ConcreteRefined(item: 4))
    print(bag.tag, bag.items, seqOnly.tag, seqOnly.items)
    print(g.0, g.1, c, u1, u2, p1, p2)
}
