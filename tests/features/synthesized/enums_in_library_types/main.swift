import Combine

func page(_ s: Page.State, _ side: Page.Side = .left, _ level: Level = .one) -> Page {
    Page(state: Just(s), side: Just(side), level: Just(level))
}
print(page(.blocked) == page(.blocked), page(.blocked) == page(.missing("a")))
print(page(.missing("a")) == page(.missing("a")), page(.missing("a")) == page(.missing("b")))
print(page(.plane(Content(id: 1))) == page(.plane(Content(id: 1))), page(.plane(Content(id: 1))) == page(.plane(Content(id: 2))))
print(page(.blocked, .left) == page(.blocked, .right), page(.blocked, .left, .two) == page(.blocked, .left, .one))
let sides: Set<Page.Side> = [.left, .left, .right]
print(sides.count, Page.State.blocked == .blocked, Level(rawValue: "two") == .two)
