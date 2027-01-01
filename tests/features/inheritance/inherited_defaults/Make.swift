func boxTotal() -> Int { return Box().total() }
func boxTag() -> String { return Box(sides: 5).tag }
func crateTotal(_ n: Int) -> Int { return Crate(tag: "c", sides: n).total() + Crate(sides: 1).total() }
func squareTotal(_ n: Int) -> Int { return Square(side: n).total() }
