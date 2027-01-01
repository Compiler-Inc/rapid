func makeAll() -> [Shape] {
    [Tile(half: 3), Tile(sides: 5), Roof(half: 2), Roof(sides: 7), Stack<Int>(half: 1), Tile(colour: "red"), Tile(own: 6)]
}

func roof(half: Int) -> Roof { Roof(half: half) }

func checked(_ n: Int) -> (Tile?, Roof?, Tile?) { (Tile(checked: n), Roof(checked: n), Tile(ownChecked: n)) }

func parsed(_ text: String) -> String {
    do {
        let made = try Roof(parsed: text)
        return "\(made.note), \(made.angle)"
    } catch ShapeError.noNumber(let text) {
        return "no number: \(text)"
    } catch {
        return "other"
    }
}

func make<S: Shape>(_ type: S.Type, _ n: Int) -> S { type.init(required: n) }

func words() -> Words {
    let words = Words("a", "four", "to")
    words.items.append("seventh")
    return words
}
