class Cell { var n = 1; let k = 2 }
class Grid { subscript(i: Int) -> Cell! { Cell() } }
struct Val { var n = 1 }
class Vals { subscript(i: Int) -> Val! { Val() } }
func f(_ g: Grid, _ v: Vals) {
    g[0].k = 4
    g[0] = Cell()
    v[0].n = 7
}
