import Foundation

func call(_ c: Counter) {
    c.add(4)
    show(c.total())
    show(c.twice())
    c.addTwo()
    show(c.isAbove(6.5))
    show(c.sum(1, 2))
    show(c.callsHidden())
    show(c.larger(c.same(nil)).total())
    show(c.localFunction(100))
    show(c.closure(3))
}

func call(_ p: Plain) {
    show(p.five())
    show(p.six())
}
