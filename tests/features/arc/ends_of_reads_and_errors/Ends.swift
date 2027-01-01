func outer() throws { three(part(1), label(2).number, try fail(label(3).number)) }
func method() throws { show(label(4).number, try part(6).check(label(5).number)) }
func index() throws { show(label(1).number, part(4)[try fail(label(3).number)]) }

func ends() {
    // What is made in memory for an index lives until the call around the read is over; the object that is read does not.
    show(part(1)[label(2).number], 0)
    show(part(3)[part(4).id], 0)
    show(shelf(label(5), 6)[label(7).number], 0)
    show(part(8)[shelf(label(9), 10)[label(11).number]], 0)
    print("a\(part(12)[label(13).number]) b\(label(14).number)")

    var total = 0
    total += part(15)[label(16).number]
    print(total)

    // An error ends the objects of the whole expression first, then what is in memory.

    for step in 0..<3 {
        do {
            switch step {
            case 0: try outer()
            case 1: try method()
            default: try index()
            }
        } catch { print("caught") }
    }
}
