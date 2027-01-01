func actions() {
    for a in [Action.plain, .run(), .run(name: "x"), .run { $0 * 2 }, .auto(), .auto(9)] { print(a.text) }
}

func places() { print(Place.at(), Place.at(y: 2), Place.named(), Place.at() == .at(1.5)) }

func loads() {
    print(Load.some(3).size, Load.some("a", ["b"]).size, Load<String>.nothing.size)
    print(Load<Int>.both().size, Load<Int>.both(3, "abc").size, Load<Int>.both { $0 * 5 }.size)
}
