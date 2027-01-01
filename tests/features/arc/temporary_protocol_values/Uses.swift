/// A value in memory stays until the call that wanted a part of it is over, an object only until its last use.
func asArguments() {
    show("box", box(1).number)
    show("next", box(2).next.number)
    show("plus", box(3).plus(shared(4).number))
    show("shared", shared(5).number)
    show("tag", shared(6).tag().number)
    show("failure", failure(7).kind)
    show("pair", pair(8).1)
}

/// What the elements of a literal needed is gone before the literal is used.
func inLiterals() {
    show([box(11).number, shared(12).number], 0)
    show([13], box(14).number)
    each(box(15).number, 16, last: box(17).number)
    print(box(18).number, box(19).next.number)
}

func types() {
    show(type(of: box(21)), 0)
    show(type(of: box(22).next), 0)
    show(type(of: shared(23)), 0)
}
