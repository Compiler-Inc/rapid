struct Pair<Element> {
    var number: Int
    var value: Element

    var total: Int {
        borrow { number }
    }

    var item: Element {
        borrow { value }
        mutate { &value }
    }
}

var pair = Pair(number: 7, value: "a")
print(pair.total, pair.item)
pair.item.append("b")
print(pair.value)
