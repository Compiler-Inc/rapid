func consume<Element, ID>(_ items: [Element], id: KeyPath<Element, ID>, _ body: (Element) -> Int) -> Int {
    var total = 0
    for item in items { total += body(item) + (item[keyPath: id] is Int ? 1 : 0) }
    return total
}

let stops: [Double] = [0.25, 0.5, 0.75]
print(consume(Array(stops.enumerated()), id: \.offset) { _, value in Int(value * 4) })
