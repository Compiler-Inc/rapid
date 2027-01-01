@MainActor func run() {
    let b = Basket(id: 4)
    print(hits({ _ = b.count }, then: { b.add("tea") }), hits({ _ = b.isEmpty }, then: { b.add("milk") }))
    print(hits({ _ = b.log }, then: { b.add("tea") }), hits({ _ = b.owner }, then: { b.owner = "me" }))
    print(b.lines, b.count, b.log, b.stamp, fill(b, to: -3), Basket.made, b.id)
    b.parent = b
    print(b.parent === b)
    let d = Derived()
    print(hits({ _ = d.a }, then: { d.b = 3 }), hits({ _ = d.b }, then: { d.b += 1 }), hits({ _ = d.a }, then: { d.a = 9 }), d.a, d.b)
}
run()
