let long = 200_000

func count(_ what: String, _ make: () -> AnyObject?) {
    gone = 0
    var head = make()
    print(what, head == nil ? "nothing" : "made", gone, terminator: " ")
    head = nil
    print("gone", gone)
}

count("links") { var h: Link?; for i in 0..<long { h = Link(i, h) }; return h }
count("silent") { var h: Silent?; for _ in 0..<long { h = Silent(h) }; return h }
count("watched") {
    var h: Watched?
    for _ in 0..<long { let w = Watched(); w.next = h; h?.back = w; h = w }
    return h
}
count("holders") { var h: Holder<String>?; for i in 0..<long { let n = Holder("\(i)"); n.next = h; h = n }; return h }
count("inner") { var h: Holder<Int>.Inner?; for _ in 0..<long { let n = Holder<Int>.Inner(); n.next = h; h = n }; return h }
count("points") { var h: Space.Point?; for _ in 0..<long { h = Space.Point(h) }; return h }
count("stations") { var h: Station?; for _ in 0..<long { h = Station(h) }; return h }
count("wagons") {
    var h: Wagon?
    for i in 0..<long { let w = i % 2 == 0 ? Wagon() : SleepingCar(); w.load = [i]; w.next = h; h = w }
    return h
}
print(trail.count)
trail = []

func steps() {
    var h: Step? = nil
    for i in 0..<3 { h = Step(i, h) }
    h = nil
}
steps(); report("steps:")

func shared() {
    let tail = Step(1, Step(0, nil))
    var a: Step? = Step(2, tail), b: Step? = Step(3, tail)
    a = nil
    report("first of two:")
    b = nil
    report("second of two:")
    print(tail.id, tail.next!.id, a == nil, b == nil)
}
shared(); report("tail:")

func ring() {
    let a = Step(7, nil)
    a.next = a
    a.next = nil
}
ring(); report("ring:")

func refused() {
    do { _ = try Shelf(shelf: -1, Shelf(shelf: 1, Shelf(shelf: 2, nil))) } catch { trail.append("refused") }
    report("shelf:")
    do { _ = try Row(row: -1, Mark("value -1"), Row(row: 1, Mark("value 1"), nil)) } catch { trail.append("refused") }
    report("row:")
    let none: Stuck? = nil
    print(none === nil)
}
refused()

func others() {
    _ = Tree(1, Tree(2, Tree(3), Tree(4)), Tree(5)); report("tree:")
    _ = Other<Int, String>(1, Other<String, Int>(2, Other<Int, String>(3, nil))); report("other:")
    _ = Leaf(1, Leaf(2, Root(3))); report("leaf:")
    _ = Twice(1, Twice(2, .some(nil))); report("twice:")
    _ = Fails(-1, Fails(1, Fails(2, nil))); report("fails:")
    let w = Wagon()
    w.next = SleepingCar()
}
others(); report("wagon:")
