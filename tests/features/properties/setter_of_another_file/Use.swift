func read() -> Int {
    let before = updates
    update("second")
    return before * 100 + (updates) * 10 + updates
}

func texts() -> String { names.joined(separator: ",") + "/" + (names.last ?? "none") + "/\(names.count)" }

func totals(_ t: Totals) -> [Int] {
    Totals.add(4)
    return [Totals.sum, (Totals.sum), t.count, (t.count), Totals.words.count, Reader.sum()]
}

func boxes() -> [Int] {
    let box = Box()
    box.raise()
    return [Box.made, box.value, (box.value) + Box.made]
}

func fromAnywhere() async -> Int {
    let first = await shown
    await show()
    return await shown * 10 + first
}
