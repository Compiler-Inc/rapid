func calls() async -> [Bool] {
    let panel = Panel()
    return [await panel.show(1), await panel.show("a"), await panel.put(1), await panel.put("a"),
            await panel.fill(1), await panel.fill("a")]
}

func more() async -> [Bool] {
    let walker = Walker()
    return [walker.go(1), await walker.go("a"), await Late().put(1)]
}
