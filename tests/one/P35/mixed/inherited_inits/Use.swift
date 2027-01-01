func useBase() {
    let a = Middle(number: 3), b = Leaf(number: 4)
    say("\(a.name) \(a.extra) \(b.name) \(b.last)")
    let c = Leaf(both: 6)
    say("\(c.name) \(c.extra) \(c.last) \(type(of: c))")
    say("\(Leaf(maybe: 1)?.last ?? "none") \(Leaf(maybe: -1)?.last ?? "none")")
    do {
        say(try Leaf(failing: false).last)
        say(try Leaf(failing: true).last)
    } catch { say("\(error)") }
    say("\(IntBox(other: 2, "made").note)")
}
