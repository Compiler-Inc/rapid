func roundsOfWhile() {
    var i = 0
    while case .two(_, let b) = two(i * 2), i < 2 {
        print("round", b.id)
        i += 1
    }
}

func roundsOfFor() {
    for case .two(let a, _) in [one(1), two(2), two(4)] { print("round", a.id) }
}

/* The box may have other holders, and the variable that it came from may change while the body runs. */
func sharedBox() {
    var shape = two(1)
    let other = shape
    if case .two(let a, _) = shape {
        shape = .empty
        print("changed, still", a.id)
    }
    if case .two = other { print("the other holder has it") }
    shape = one(3)
    if case .one(_) = shape {
        shape = .empty
        print("ended before")
    }
}

func shapesOfRounds() {
    for case .one(_) in Shapes(left: 3) { print("no name") }
}
