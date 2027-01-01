import Foundation
class Cell { var n = 1; let k = 2; var next: Cell! }
class Grid { subscript(i: Int) -> Cell! { Cell() }; var one: Cell! { Cell() }; func at(_ i: Int) -> Cell! { Cell() } }
struct Val { var n = 1 }
class Vals { subscript(i: Int) -> Val! { Val() }; subscript(set i: Int) -> Val! { get { Val() } set {} } }
func f(_ g: Grid, _ v: Vals) {
    g[0].n = 4
    g[0].n += 4
    g.one.n = 5
    g.at(1).n = 5
    g[0].next.n = 6
    v[set: 1].n = 7
}
let n = Grid()[0].n
let o = Grid()[0]
