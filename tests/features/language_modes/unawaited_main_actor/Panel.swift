@preconcurrency @MainActor
class Panel {
    var width = 3
    let title: String

    init(title: String) { self.title = title }

    func grow() -> Int {
        width += 1
        return width
    }
}

/* Has its actor from the class above, and from before concurrency like that one. */
class WidePanel: Panel {
    var extra = 10
    override func grow() -> Int { super.grow() + extra }
}

@MainActor let sizes = [1, 2]

@MainActor
struct Theme {
    static let standard = Theme()
    var accent = "blue"
    nonisolated init() {}
}

#if swift(>=6)
@MainActor
func grown(_ title: String) -> Int { WidePanel(title: title).grow() }
@MainActor
func total() -> Int { sizes.reduce(0, +) }
func text(_ title: String) async -> String {
    let panel = await Panel(title: title)
    return "\(await panel.grow()) \(panel.title) \(await sizes) \(await Theme.standard.accent)"
}
#else
/* Language mode 5 only warns: one that cannot wait uses them where it is, one that can goes to the actor all the same. */
func grown(_ title: String) -> Int {
    let panel = WidePanel(title: title)
    panel.extra += panel.width
    return panel.grow()
}
func total() -> Int { sizes.reduce(0, +) }
func text(_ title: String) async -> String {
    let panel = Panel(title: title)
    return "\(panel.grow()) \(panel.title) \(sizes) \(Theme.standard.accent)"
}
#endif
