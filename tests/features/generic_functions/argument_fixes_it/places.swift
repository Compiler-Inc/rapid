func cells(_ list: List) -> Cell? {
    let rows = Registration<RowCell, Int> { cell, item in print("fill", cell.tag, item) }
    let maybe: RowCell? = list.cell(using: rows, item: 4)
    print(maybe?.tag ?? "none")
    let provider: (Int) -> Cell? = { item in list.cell(using: rows, item: item) }
    print(provider(5)?.tag ?? "none")
    return list.cell(using: rows, item: nil)
}

func opened() {
    let one: Int? = open(Wrapped(value: 3))
    let two: Int?? = open(Wrapped(value: 3))
    let three: Any = open(Wrapped(value: 3))
    print(one as Any, two as Any, three)
}

/* Neither side of a choice decides alone what T is. */
func choices(_ first: Bool, _ maybe: Int?, _ number: Double) {
    print(same(first ? 1 : maybe) as Any)
    print(same(first ? maybe : 1) as Any)
    print(same(first ? nil : maybe) as Any)
    print(same(first ? 1 : 2.5))
    print(same(first ? 1 : number))
    let whole: Double = same(first ? 1 : 2)
    print(whole)
    print(pair(first ? 1 : maybe, 7))
    print([1, 2].map { first ? $0 : maybe })
    print(max(first ? 1 : 0, number))
}

/* A name has its type wherever it stands. */
func named(_ box: Wrapped<Int>, _ maybe: Wrapped<Int?>) {
    let one: Int? = open(box)
    let two: Int? = open(maybe)
    let three: Int?? = open(maybe)
    print(one as Any, two as Any, three as Any)
}
