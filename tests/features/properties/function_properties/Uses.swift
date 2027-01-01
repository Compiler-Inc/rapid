func connect(_ button: Button, _ log: @escaping (String) -> Void) {
    button.onTap = { log("tap") }
    button.onChange = { n, s in log("\(n)\(s)"); return n > 1 }
    button.done = { log("done") }
    button.convert = { "<\($0)>" }
    button.throwing = { 7 }
    button.other = button
}

func disconnect(_ button: Button) {
    button.onTap = nil
    button.onChange = nil
    button.done = {}
}

func twice(_ button: Button) {
    let old = button.onTap
    button.onTap = { old?(); old?() }
}

func painted(_ style: Style, _ n: Int) -> String {
    var copy = style
    if copy.paint == nil { copy.paint = { $0 + 1 } }
    let paint = copy.paint!
    return copy.name(paint(n))
}

@MainActor func fill(_ screen: Screen, _ log: @escaping (String) -> Void) {
    screen.steps.append { 1 }
    screen.steps.append { 2 }
    screen.named["double"] = { $0 * 2 }
    screen.update = { n in log("update \(n)") }
}

@MainActor func sum(_ screen: Screen) -> Int { screen.steps.reduce(0) { $0 + $1() } + (screen.named["double"]?(4) ?? 0) }
