func loadRows(into screen: Screen, count: Int) async -> Int {
    var last = -1
    for n in 0..<count {
        await Task.yield()
        last = await screen.show("row \(n * 5)")
    }
    await screen.select(count - 1)
    return last + screen.version()
}

@MainActor
func render(_ screen: Screen) -> String {
    screen.scale *= 2
    let mark = screen.selected.map { screen.rows[$0] } ?? "nothing"
    return "\(screen.title) x\(screen.scale) \(screen.rows) \(mark)"
}
