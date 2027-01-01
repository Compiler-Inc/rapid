private struct Spot {
    var x: Int
    var y: Int

    func show(_ number: Int) -> Int { return x + number }
    func show(_ text: String) -> String { return "spot text " + text }
    func both() { print(show("own")); print(show(10)) }
}

private func show(_ number: Int) { print("number", number) }
private func show(_ text: String) { print("text", text) }
private func show(_ spot: Spot) { print("spot", spot.x, spot.y) }
private func show(_ number: Int, times: Int = 3) { print("times", number, times) }

private func pick() -> String { return "word" }
private func pick() -> Int { return 12 }

func useOverloads() {
    show("one")
    show(2)
    show(Spot(x: 4, y: 5))
    show(6, times: 7)
    let number: Int = pick()
    let text: String = pick()
    print(number, text)
    let spot = Spot(x: 1, y: 2)
    print(spot.show("three"))
    print(spot.show(4))
    spot.both()
}
