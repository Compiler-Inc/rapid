func total(_ sides: Shape.Sides) -> Shape.Side { sides.reduce(0, +) }

struct Kept {
    var last: Aliased.Side
    var all: Shape.Sides = []
}

func aliases() {
    var kept = Kept(last: 2)
    kept.all = Square(side: 3).sides
    kept.last = total(kept.all)
    let far: Step300 = kept.last
    print(kept, far.up(), type(of: kept.last), Shape.Side.max == Int.max)
}
