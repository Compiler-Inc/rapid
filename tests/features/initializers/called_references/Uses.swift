func run() {
    let a = (Item.init)(7)
    let b = ((Item.init))("ok")
    let c = Item.init(tag:)(9)
    let d = (Item.init(tag:))("hi")
    let e = (String.init)(42)
    let f = String.init(_:)(99)
    let g = (Array.init)(repeating: 3, count: 2)
    let h = Array.init(_:)([4, 5])
    let i = (Int.init)("12") ?? 0
    let j = Int.init(_:)("34") ?? 0
    let pairs = [("a", 1), ("b", 2)].map(Pair.init)
    let arrays = zip([1, 2], [2, 1]).map(Array.init)
    print(a.label, b.label, c.label, d.label)
    print(e, f, g, h, i, j)
    print(pairs.map { "\($0.left)=\($0.right)" }, arrays)
}
